package translate

import (
	"errors"
	"fmt"
	"os"
	"strings"
)

// Document — текстовый документ, разбитый на абзацы (разделитель — пустая строка).
type Document struct{ Paragraphs []string }

// LoadDocument читает UTF-8 файл с диска.
func LoadDocument(path string) (*Document, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("не удалось открыть %s", path)
	}
	var paragraphs, current []string
	for _, line := range strings.Split(strings.ReplaceAll(string(data), "\r\n", "\n"), "\n") {
		if strings.TrimSpace(line) == "" {
			if len(current) > 0 {
				paragraphs = append(paragraphs, strings.Join(current, "\n"))
				current = nil
			}
			continue
		}
		current = append(current, line)
	}
	if len(current) > 0 {
		paragraphs = append(paragraphs, strings.Join(current, "\n"))
	}
	if len(paragraphs) == 0 {
		return nil, errors.New("документ пуст: " + path)
	}
	return &Document{paragraphs}, nil
}

// Translated переводит документ по абзацам любым Translator.
func (d *Document) Translated(t Translator, lang Languages) (*Document, error) {
	out := make([]string, len(d.Paragraphs))
	for i, p := range d.Paragraphs {
		r, err := t.Translate(p, lang)
		if err != nil {
			return nil, fmt.Errorf("абзац %d: %w", i+1, err)
		}
		out[i] = r
	}
	return &Document{out}, nil
}

// Save записывает документ в файл.
func (d *Document) Save(path string) error {
	return os.WriteFile(path, []byte(strings.Join(d.Paragraphs, "\n\n")+"\n"), 0o644)
}

// Bytes — общий размер текста.
func (d *Document) Bytes() int {
	n := 0
	for _, p := range d.Paragraphs {
		n += len(p)
	}
	return n
}
