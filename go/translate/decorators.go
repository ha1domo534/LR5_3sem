package translate

import (
	"bufio"
	"errors"
	"fmt"
	"io"
	"os"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode"
	"unicode/utf8"
)

// ---------------- Chunking ----------------

// Chunking делит текст на части не длиннее MaxBytes по границам предложений и слов,
// не разрезая символы UTF-8, переводит части по отдельности и склеивает результат.
type Chunking struct {
	Inner    Translator
	MaxBytes int
}

// NewChunking проверяет параметры декоратора.
func NewChunking(inner Translator, maxBytes int) (*Chunking, error) {
	if inner == nil || maxBytes < 8 {
		return nil, errors.New("Chunking: нужен переводчик и размер части не меньше 8 байт")
	}
	return &Chunking{Inner: inner, MaxBytes: maxBytes}, nil
}

func sentences(text string) []string {
	var out []string
	start := 0
	for i := 0; i < len(text); i++ {
		c := text[i]
		if (c == '.' || c == '!' || c == '?' || c == '\n') && (i+1 == len(text) || isSpace(text[i+1])) {
			for i+1 < len(text) && isSpace(text[i+1]) {
				i++
			}
			out = append(out, text[start:i+1])
			start = i + 1
		}
	}
	if start < len(text) {
		out = append(out, text[start:])
	}
	return out
}

func isSpace(c byte) bool { return c == ' ' || c == '\t' || c == '\n' || c == '\r' }

func splitLong(piece string, maxBytes int, out []string) []string {
	for len(piece) > maxBytes {
		cut := strings.LastIndexByte(piece[:maxBytes], ' ')
		if cut <= 0 {
			cut = maxBytes
			for cut > 0 && !utf8.RuneStart(piece[cut]) {
				cut--
			}
		} else {
			cut++
		}
		out = append(out, piece[:cut])
		piece = piece[cut:]
	}
	if piece != "" {
		out = append(out, piece)
	}
	return out
}

// Split возвращает части текста; их конкатенация равна исходному тексту.
func Split(text string, maxBytes int) []string {
	var pieces []string
	for _, s := range sentences(text) {
		if len(s) <= maxBytes {
			pieces = append(pieces, s)
		} else {
			pieces = splitLong(s, maxBytes, pieces)
		}
	}
	var chunks []string
	current := ""
	for _, p := range pieces {
		if current != "" && len(current)+len(p) > maxBytes {
			chunks = append(chunks, current)
			current = ""
		}
		current += p
	}
	if current != "" {
		chunks = append(chunks, current)
	}
	return chunks
}

// Translate реализует Translator.
func (c *Chunking) Translate(text string, lang Languages) (string, error) {
	var out strings.Builder
	for _, chunk := range Split(text, c.MaxBytes) {
		core := strings.TrimSpace(chunk)
		if core == "" {
			out.WriteString(chunk)
			continue
		}
		b := strings.Index(chunk, core)
		t, err := c.Inner.Translate(core, lang)
		if err != nil {
			return "", err
		}
		out.WriteString(chunk[:b] + t + chunk[b+len(core):])
	}
	return out.String(), nil
}

// Describe реализует Translator.
func (c *Chunking) Describe() string {
	return fmt.Sprintf("Chunking≤%d(%s)", c.MaxBytes, c.Inner.Describe())
}

// ---------------- Caching ----------------

// Caching запоминает переводы, чтобы повторяющиеся фрагменты не расходовали лимит API.
type Caching struct {
	Inner        Translator
	mu           sync.Mutex
	cache        map[string]string
	Hits, Misses int
}

// NewCaching создаёт кэширующий декоратор.
func NewCaching(inner Translator) *Caching {
	return &Caching{Inner: inner, cache: map[string]string{}}
}

// Translate реализует Translator.
func (c *Caching) Translate(text string, lang Languages) (string, error) {
	key := lang.Key() + "\n" + text
	c.mu.Lock()
	if t, ok := c.cache[key]; ok {
		c.Hits++
		c.mu.Unlock()
		return t, nil
	}
	c.Misses++
	c.mu.Unlock()
	t, err := c.Inner.Translate(text, lang)
	if err != nil {
		return "", err
	}
	c.mu.Lock()
	c.cache[key] = t
	c.mu.Unlock()
	return t, nil
}

// Describe реализует Translator.
func (c *Caching) Describe() string { return "Cache(" + c.Inner.Describe() + ")" }

// ---------------- Retry ----------------

// Retry повторяет запрос при временных ошибках с удвоением задержки.
type Retry struct {
	Inner      Translator
	Attempts   int
	FirstDelay time.Duration
	Sleep      func(time.Duration)
}

// NewRetry создаёт декоратор повторов.
func NewRetry(inner Translator, attempts int, firstDelay time.Duration) (*Retry, error) {
	if attempts < 1 {
		return nil, errors.New("Retry: число попыток должно быть не меньше 1")
	}
	return &Retry{Inner: inner, Attempts: attempts, FirstDelay: firstDelay, Sleep: time.Sleep}, nil
}

// Translate реализует Translator.
func (r *Retry) Translate(text string, lang Languages) (string, error) {
	delay := r.FirstDelay
	for attempt := 1; ; attempt++ {
		t, err := r.Inner.Translate(text, lang)
		if err == nil || !IsRetryable(err) || attempt >= r.Attempts {
			return t, err
		}
		r.Sleep(delay)
		delay *= 2
	}
}

// Describe реализует Translator.
func (r *Retry) Describe() string {
	return fmt.Sprintf("Retry×%d(%s)", r.Attempts, r.Inner.Describe())
}

// ---------------- Glossary ----------------

type term struct{ source, target string }

// Glossary заменяет термины метками {0}, {1}... до перевода и подставляет
// заданный перевод терминов после него.
type Glossary struct {
	Inner Translator
	terms []term // длинные термины первыми
}

// NewGlossary создаёт декоратор с глоссарием.
func NewGlossary(inner Translator, terms map[string]string) *Glossary {
	g := &Glossary{Inner: inner}
	for s, t := range terms {
		g.terms = append(g.terms, term{strings.ToLower(s), t})
	}
	sort.Slice(g.terms, func(i, j int) bool {
		if len(g.terms[i].source) != len(g.terms[j].source) {
			return len(g.terms[i].source) > len(g.terms[j].source)
		}
		return g.terms[i].source < g.terms[j].source
	})
	return g
}

// LoadGlossary читает строки «термин = перевод».
func LoadGlossary(path string) (map[string]string, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, fmt.Errorf("не удалось открыть глоссарий %s", path)
	}
	defer func() { _ = f.Close() }()
	terms := map[string]string{}
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		line := strings.TrimSpace(sc.Text())
		if line == "" || line[0] == '#' {
			continue
		}
		s, t, ok := strings.Cut(line, "=")
		if !ok {
			return nil, fmt.Errorf("%s: строка без '=': %s", path, line)
		}
		terms[strings.TrimSpace(s)] = strings.TrimSpace(t)
	}
	return terms, sc.Err()
}

func wordByte(c byte) bool {
	return c < 128 && (unicode.IsLetter(rune(c)) || unicode.IsDigit(rune(c)) || c == '\'')
}

// Translate реализует Translator.
func (g *Glossary) Translate(text string, lang Languages) (string, error) {
	lower := strings.ToLower(text) // для ASCII длины совпадают; термины — латиница
	if len(lower) != len(text) {
		lower = text
	}
	var marked strings.Builder
	var used []int
	for i := 0; i < len(text); {
		matched := false
		if i == 0 || !wordByte(text[i-1]) {
			for t, tm := range g.terms {
				end := i + len(tm.source)
				if strings.HasPrefix(lower[i:], tm.source) && (end == len(text) || !wordByte(text[end])) {
					marked.WriteString("{" + strconv.Itoa(len(used)) + "}")
					used = append(used, t)
					i, matched = end, true
					break
				}
			}
		}
		if !matched {
			marked.WriteByte(text[i])
			i++
		}
	}
	if len(used) == 0 {
		return g.Inner.Translate(text, lang)
	}
	result, err := g.Inner.Translate(marked.String(), lang)
	if err != nil {
		return "", err
	}
	for k, t := range used {
		tag := "{" + strconv.Itoa(k) + "}"
		pos := strings.Index(result, tag)
		if pos < 0 {
			continue
		}
		before := strings.TrimRight(result[:pos], " \n")
		translation := g.terms[t].target
		if before == "" || strings.ContainsAny(before[len(before)-1:], ".!?") {
			translation = CapitalizeFirst(translation)
		}
		result = result[:pos] + translation + result[pos+len(tag):]
	}
	return result, nil
}

// Describe реализует Translator.
func (g *Glossary) Describe() string {
	return fmt.Sprintf("Glossary[%d](%s)", len(g.terms), g.Inner.Describe())
}

// ---------------- Logging ----------------

// Logging пишет в журнал размер, длительность и результат каждого вызова.
type Logging struct {
	Inner Translator
	Out   io.Writer
	mu    sync.Mutex
	calls int
}

// Translate реализует Translator.
func (l *Logging) Translate(text string, lang Languages) (string, error) {
	l.mu.Lock()
	l.calls++
	n := l.calls
	l.mu.Unlock()
	start := time.Now()
	t, err := l.Inner.Translate(text, lang)
	ms := float64(time.Since(start).Microseconds()) / 1000
	l.mu.Lock()
	defer l.mu.Unlock()
	if err != nil {
		_, _ = fmt.Fprintf(l.Out, "[%d] %s %d Б: ОШИБКА %v, %.3f мс\n", n, lang.Key(), len(text), err, ms)
	} else {
		_, _ = fmt.Fprintf(l.Out, "[%d] %s %d Б -> %d Б, %.3f мс\n", n, lang.Key(), len(text), len(t), ms)
	}
	return t, err
}

// Describe реализует Translator.
func (l *Logging) Describe() string { return "Logging(" + l.Inner.Describe() + ")" }
