package translate

import (
	"bytes"
	"errors"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
	"time"
)

var enRu = Languages{"en", "ru"}

// fake переводит в верхний регистр и может падать заданное число раз.
type fake struct {
	calls, failures int
	permanent       bool
	received        []string
}

func (f *fake) Translate(text string, _ Languages) (string, error) {
	f.calls++
	f.received = append(f.received, text)
	if f.failures > 0 {
		f.failures--
		return "", &Error{Msg: "сбой", Retryable: !f.permanent}
	}
	return strings.ToUpper(text), nil
}
func (f *fake) Describe() string { return "Fake" }

func TestParseLanguages(t *testing.T) {
	if l, err := ParseLanguages("EN", "ru"); err != nil || l.Key() != "en|ru" {
		t.Fatal(l, err)
	}
	for _, p := range [][2]string{{"eng", "ru"}, {"en", "EN"}, {"e1", "ru"}} {
		if _, err := ParseLanguages(p[0], p[1]); err == nil {
			t.Fatal(p)
		}
	}
}

func TestDictionary(t *testing.T) {
	d := NewDictionary("en|ru", map[string]string{"the": "-", "cat": "кот", "sleeps": "спит", "run": "бег"})
	if got, _ := d.Translate("The cat sleeps, cat runs!", enRu); got != "Кот спит, кот runs!" {
		t.Fatal(got)
	}
	if _, err := d.Translate("cat", Languages{"en", "de"}); err == nil {
		t.Fatal("ожидалась ошибка пары языков")
	}
	file, err := LoadDictionary("../data/dict_en_ru.txt")
	if err != nil {
		t.Fatal(err)
	}
	if got, _ := file.Translate("The translator reads a text document.", enRu); got != "Переводчик читает текст документ." {
		t.Fatal(got)
	}
	if _, err := LoadDictionary("../data/нет.txt"); err == nil {
		t.Fatal("ожидалась ошибка")
	}
}

func TestSplit(t *testing.T) {
	text := "First sentence here. Second one is longer than that. Third."
	parts := Split(text, 30)
	if strings.Join(parts, "") != text || parts[0] != "First sentence here. " {
		t.Fatal(parts)
	}
	for _, p := range parts {
		if len(p) > 30 {
			t.Fatal(p)
		}
	}
	for _, p := range Split(strings.Repeat("Я", 20), 9) {
		if len(p) > 9 || len(p)%2 != 0 {
			t.Fatalf("разрезан символ: %q", p)
		}
	}
}

func TestChunkingKeepsSpacing(t *testing.T) {
	f := &fake{}
	c, _ := NewChunking(f, 16)
	if got, _ := c.Translate("one two. three four five six.", enRu); got != "ONE TWO. THREE FOUR FIVE SIX." {
		t.Fatal(got)
	}
	if f.calls < 2 {
		t.Fatal("текст не разбит")
	}
	if _, err := NewChunking(nil, 64); err == nil {
		t.Fatal("nil должен отклоняться")
	}
}

func TestCaching(t *testing.T) {
	f := &fake{}
	c := NewCaching(f)
	_, _ = c.Translate("hello", enRu)
	_, _ = c.Translate("hello", enRu)
	_, _ = c.Translate("hello", Languages{"en", "de"})
	if f.calls != 2 || c.Hits != 1 || c.Misses != 2 {
		t.Fatal(f.calls, c.Hits, c.Misses)
	}
	f.failures = 1
	if _, err := c.Translate("bad", enRu); err == nil {
		t.Fatal("ошибка не должна кэшироваться как результат")
	}
	if got, _ := c.Translate("bad", enRu); got != "BAD" {
		t.Fatal(got)
	}
}

func TestRetry(t *testing.T) {
	f := &fake{failures: 2}
	r, _ := NewRetry(f, 3, 100*time.Millisecond)
	var delays []time.Duration
	r.Sleep = func(d time.Duration) { delays = append(delays, d) }
	if got, err := r.Translate("x", enRu); err != nil || got != "X" || f.calls != 3 {
		t.Fatal(got, err, f.calls)
	}
	if !reflect.DeepEqual(delays, []time.Duration{100 * time.Millisecond, 200 * time.Millisecond}) {
		t.Fatal(delays)
	}
	f = &fake{failures: 5}
	r, _ = NewRetry(f, 3, 0)
	r.Sleep = func(time.Duration) {}
	if _, err := r.Translate("x", enRu); err == nil || f.calls != 3 {
		t.Fatal(err, f.calls)
	}
	f = &fake{failures: 1, permanent: true}
	r.Inner = f
	if _, err := r.Translate("x", enRu); err == nil || f.calls != 1 {
		t.Fatal("постоянная ошибка не должна повторяться")
	}
	if _, err := NewRetry(f, 0, 0); err == nil {
		t.Fatal("0 попыток")
	}
}

func TestGlossary(t *testing.T) {
	f := &fake{}
	g := NewGlossary(f, map[string]string{"decorator pattern": "паттерн «Декоратор»", "API": "API"})
	got, _ := g.Translate("use the Decorator Pattern with api", enRu)
	if got != "USE THE паттерн «Декоратор» WITH API" || f.received[0] != "use the {0} with {1}" {
		t.Fatal(got, f.received)
	}
	if got, _ := g.Translate("Decorator pattern.", enRu); got != "Паттерн «Декоратор»." {
		t.Fatal(got)
	}
	if got, _ := g.Translate("rapid", enRu); got != "RAPID" {
		t.Fatal(got)
	}
}

func TestLogging(t *testing.T) {
	f := &fake{}
	var buf bytes.Buffer
	l := &Logging{Inner: f, Out: &buf}
	_, _ = l.Translate("abc", enRu)
	f.failures = 1
	_, _ = l.Translate("de", enRu)
	s := buf.String()
	if !strings.Contains(s, "[1] en|ru 3 Б -> 3 Б") || !strings.Contains(s, "[2] en|ru 2 Б: ОШИБКА сбой") {
		t.Fatal(s)
	}
}

func TestChainDescription(t *testing.T) {
	c, _ := NewChunking(NewDictionary("en|ru", map[string]string{"cat": "кот"}), 64)
	chain := NewCaching(c)
	if chain.Describe() != "Cache(Chunking≤64(Dictionary[en|ru, 1 слов]))" {
		t.Fatal(chain.Describe())
	}
	if got, _ := chain.Translate("cat. cat.", enRu); got != "кот. кот." {
		t.Fatal(got)
	}
}

func TestParseResponse(t *testing.T) {
	got, err := ParseResponse([]byte(`{"responseData":{"translatedText":"Привет"},"responseStatus":200}`))
	if err != nil || got != "Привет" {
		t.Fatal(got, err)
	}
	_, err = ParseResponse([]byte(`{"responseData":{"translatedText":""},"responseStatus":"403","responseDetails":"INVALID LANGUAGE PAIR"}`))
	if err == nil || IsRetryable(err) || !strings.Contains(err.Error(), "INVALID LANGUAGE PAIR") {
		t.Fatal(err)
	}
	if _, err := ParseResponse([]byte("<html>")); err == nil {
		t.Fatal("html")
	}
}

func TestMyMemoryWithMockServer(t *testing.T) {
	var queries []string
	n := 0
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n++
		queries = append(queries, r.URL.Query().Get("q")+" "+r.URL.Query().Get("langpair"))
		if n == 2 {
			w.WriteHeader(http.StatusServiceUnavailable)
			return
		}
		_, _ = w.Write([]byte(`{"responseData":{"translatedText":"Привет, мир"},"responseStatus":200}`))
	}))
	defer srv.Close()

	api, err := NewMyMemory(srv.URL, 5*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	if got, err := api.Translate("Hello, world", enRu); err != nil || got != "Привет, мир" {
		t.Fatal(got, err)
	}
	r, _ := NewRetry(api, 2, 0)
	if _, err := r.Translate("Again", enRu); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(queries, []string{"Hello, world en|ru", "Again en|ru", "Again en|ru"}) {
		t.Fatal(queries)
	}
	if _, err := api.Translate(strings.Repeat("a", 501), enRu); err == nil {
		t.Fatal("длинный запрос")
	}
	if _, err := NewMyMemory("ftp://x", time.Second); err == nil {
		t.Fatal("ftp")
	}
	closed, _ := NewMyMemory("http://127.0.0.1:9", time.Second)
	if _, err := closed.Translate("hi", enRu); !IsRetryable(err) {
		t.Fatal("сетевая ошибка должна быть повторяемой", err)
	}
}

func TestDocumentRoundTrip(t *testing.T) {
	dir := t.TempDir()
	in := filepath.Join(dir, "in.txt")
	if err := os.WriteFile(in, []byte("first line\nsecond line\r\n\n\nnext paragraph\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	doc, err := LoadDocument(in)
	if err != nil || len(doc.Paragraphs) != 2 {
		t.Fatal(doc, err)
	}
	res, _ := doc.Translated(&fake{}, enRu)
	out := filepath.Join(dir, "out.txt")
	if err := res.Save(out); err != nil {
		t.Fatal(err)
	}
	data, _ := os.ReadFile(out)
	if string(data) != "FIRST LINE\nSECOND LINE\n\nNEXT PARAGRAPH\n" {
		t.Fatalf("%q", data)
	}
	if _, err := doc.Translated(&fake{failures: 1, permanent: true}, enRu); err == nil || !errors.As(err, new(*Error)) {
		t.Fatal(err)
	}
	empty := filepath.Join(dir, "e.txt")
	if err := os.WriteFile(empty, []byte("\n \n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if _, err := LoadDocument(empty); err == nil {
		t.Fatal("пустой документ")
	}
}
