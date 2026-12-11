// Package translate — переводчик текстового документа на основе паттерна «Декоратор».
//
// Translator — общий интерфейс компонента. Конкретные компоненты: Dictionary
// (офлайн-словарь) и MyMemory (Translate API). Декораторы (decorators.go) реализуют
// тот же интерфейс, хранят обёрнутый Translator и добавляют по одной обязанности.
package translate

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"strings"
	"time"
	"unicode"
	"unicode/utf8"
)

// Languages — пара языков (коды ISO 639-1).
type Languages struct{ From, To string }

// Key возвращает пару в формате API: "en|ru".
func (l Languages) Key() string { return l.From + "|" + l.To }

// ParseLanguages проверяет коды языков.
func ParseLanguages(from, to string) (Languages, error) {
	valid := func(c string) bool {
		return len(c) == 2 && isLatin(rune(c[0])) && isLatin(rune(c[1]))
	}
	if !valid(from) || !valid(to) {
		return Languages{}, errors.New("код языка — две латинские буквы (en, ru, de)")
	}
	l := Languages{strings.ToLower(from), strings.ToLower(to)}
	if l.From == l.To {
		return Languages{}, errors.New("языки источника и перевода совпадают")
	}
	return l, nil
}

// Translator — компонент паттерна «Декоратор».
type Translator interface {
	Translate(text string, lang Languages) (string, error)
	Describe() string
}

// Error — ошибка перевода; Retryable означает временный сбой (сеть, 429, 5xx).
type Error struct {
	Msg       string
	Retryable bool
}

func (e *Error) Error() string { return e.Msg }

// IsRetryable сообщает, имеет ли смысл повторить запрос.
func IsRetryable(err error) bool {
	var te *Error
	return errors.As(err, &te) && te.Retryable
}

func isLatin(r rune) bool { return r < 128 && unicode.IsLetter(r) }

// CapitalizeFirst делает заглавной первую букву строки.
func CapitalizeFirst(s string) string {
	r, n := utf8.DecodeRuneInString(s)
	if r == utf8.RuneError {
		return s
	}
	return string(unicode.ToUpper(r)) + s[n:]
}

// ---------------- Dictionary ----------------

// Dictionary переводит слово за словом; перевод «-» удаляет слово (артикли, связки).
type Dictionary struct {
	key   string
	words map[string]string
}

// NewDictionary создаёт словарь для пары key ("en|ru").
func NewDictionary(key string, words map[string]string) *Dictionary {
	lower := make(map[string]string, len(words))
	for w, t := range words {
		lower[strings.ToLower(w)] = t
	}
	return &Dictionary{key: key, words: lower}
}

// LoadDictionary читает файл: заголовок «# en|ru», затем строки «слово = перевод».
func LoadDictionary(path string) (*Dictionary, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, fmt.Errorf("не удалось открыть словарь %s", path)
	}
	defer func() { _ = f.Close() }()
	key, words := "", map[string]string{}
	sc := bufio.NewScanner(f)
	for n := 1; sc.Scan(); n++ {
		line := strings.TrimSpace(sc.Text())
		switch {
		case line == "":
		case line[0] == '#':
			if key == "" {
				key = strings.TrimSpace(line[1:])
			}
		default:
			w, t, ok := strings.Cut(line, "=")
			w, t = strings.TrimSpace(w), strings.TrimSpace(t)
			if !ok || w == "" || t == "" {
				return nil, fmt.Errorf("%s:%d: ожидается «слово = перевод»", path, n)
			}
			words[w] = t
		}
	}
	if err := sc.Err(); err != nil {
		return nil, err
	}
	if len(key) != 5 || key[2] != '|' {
		return nil, fmt.Errorf("%s: нет заголовка вида '# en|ru'", path)
	}
	return NewDictionary(key, words), nil
}

// Translate реализует Translator.
func (d *Dictionary) Translate(text string, lang Languages) (string, error) {
	if lang.Key() != d.key {
		return "", &Error{Msg: "словарь поддерживает только " + d.key}
	}
	var out strings.Builder
	capitalizeNext := false
	for i := 0; i < len(text); {
		if !isLatin(rune(text[i])) {
			if text[i] != ' ' {
				capitalizeNext = false
			}
			out.WriteByte(text[i])
			i++
			continue
		}
		j := i
		for j < len(text) && (isLatin(rune(text[j])) || text[j] == '\'') {
			j++
		}
		word := text[i:j]
		upper := capitalizeNext || unicode.IsUpper(rune(word[0]))
		capitalizeNext = false
		t, ok := d.words[strings.ToLower(word)]
		switch {
		case !ok:
			t = word
		case t == "-":
			capitalizeNext = upper
			if j < len(text) && text[j] == ' ' {
				j++
			}
			i = j
			continue
		}
		if upper {
			t = CapitalizeFirst(t)
		}
		out.WriteString(t)
		i = j
	}
	return out.String(), nil
}

// Describe реализует Translator.
func (d *Dictionary) Describe() string {
	return fmt.Sprintf("Dictionary[%s, %d слов]", d.key, len(d.words))
}

// ---------------- MyMemory ----------------

// MaxRequestBytes — ограничение бесплатного MyMemory API на длину запроса.
const MaxRequestBytes = 500

// MyMemory — клиент Translate API (https://mymemory.translated.net):
// GET <base>/get?q=<текст>&langpair=en|ru → JSON responseData.translatedText.
type MyMemory struct {
	BaseURL string
	Client  *http.Client
}

// DefaultBaseURL — TRANSLATE_API_URL или адрес настоящего сервиса.
func DefaultBaseURL() string {
	if v := os.Getenv("TRANSLATE_API_URL"); v != "" {
		return v
	}
	return "https://api.mymemory.translated.net"
}

// NewMyMemory проверяет адрес и создаёт клиента с таймаутом.
func NewMyMemory(base string, timeout time.Duration) (*MyMemory, error) {
	base = strings.TrimRight(base, "/")
	if !strings.HasPrefix(base, "http://") && !strings.HasPrefix(base, "https://") {
		return nil, errors.New("адрес API должен начинаться с http:// или https://")
	}
	return &MyMemory{BaseURL: base, Client: &http.Client{Timeout: timeout}}, nil
}

type apiResponse struct {
	ResponseData struct {
		TranslatedText string `json:"translatedText"`
	} `json:"responseData"`
	ResponseStatus  json.RawMessage `json:"responseStatus"` // сервис присылает и число, и строку
	ResponseDetails string          `json:"responseDetails"`
}

// ParseResponse извлекает перевод из ответа API.
func ParseResponse(body []byte) (string, error) {
	var r apiResponse
	if err := json.Unmarshal(body, &r); err != nil || r.ResponseStatus == nil {
		return "", &Error{Msg: "некорректный ответ API"}
	}
	status := strings.Trim(string(r.ResponseStatus), `"`)
	if status != "200" {
		return "", &Error{
			Msg:       fmt.Sprintf("API вернул %s: %s", status, r.ResponseDetails),
			Retryable: status == "429" || strings.HasPrefix(status, "5"),
		}
	}
	return r.ResponseData.TranslatedText, nil
}

// Translate реализует Translator.
func (m *MyMemory) Translate(text string, lang Languages) (string, error) {
	if len(text) > MaxRequestBytes {
		return "", &Error{Msg: fmt.Sprintf("запрос длиннее %d байт", MaxRequestBytes)}
	}
	if strings.TrimSpace(text) == "" {
		return text, nil
	}
	q := url.Values{"q": {text}, "langpair": {lang.Key()}}
	req, err := http.NewRequest(http.MethodGet, m.BaseURL+"/get?"+q.Encode(), nil)
	if err != nil {
		return "", &Error{Msg: err.Error()}
	}
	req.Header.Set("User-Agent", "lr5-translator/1.0")
	resp, err := m.Client.Do(req)
	if err != nil {
		var ue *url.Error
		if errors.As(err, &ue) {
			err = ue.Err // без URL запроса: в нём текст документа
		}
		return "", &Error{Msg: "сеть: " + err.Error(), Retryable: true}
	}
	defer func() { _ = resp.Body.Close() }()
	body, err := io.ReadAll(io.LimitReader(resp.Body, 1<<20))
	if err != nil {
		return "", &Error{Msg: "сеть: " + err.Error(), Retryable: true}
	}
	if resp.StatusCode == http.StatusTooManyRequests || resp.StatusCode >= 500 {
		return "", &Error{Msg: fmt.Sprintf("HTTP %d", resp.StatusCode), Retryable: true}
	}
	if resp.StatusCode != http.StatusOK {
		return "", &Error{Msg: fmt.Sprintf("HTTP %d", resp.StatusCode)}
	}
	return ParseResponse(body)
}

// Describe реализует Translator.
func (m *MyMemory) Describe() string { return "MyMemoryAPI[" + m.BaseURL + "]" }
