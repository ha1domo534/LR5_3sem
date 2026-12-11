// ЛР5, вариант 16. Переводчик текстового документа (паттерн «Декоратор»).
//
//	translator [-i вход] [-o выход] [-from en] [-to ru] [-engine dict|api]
//	           [-dict словарь] [-glossary файл] [-log журнал] [-chunk байт] [-retries N]
//
// engine=api обращается к Translate API (MyMemory); адрес можно заменить
// переменной окружения TRANSLATE_API_URL (например, на локальный тестовый сервер).
package main

import (
	"errors"
	"flag"
	"fmt"
	"os"
	"time"

	"lr5/translate"
)

func run() error {
	input := flag.String("i", "data/input_en.txt", "входной документ")
	output := flag.String("o", "data/output_ru.txt", "файл перевода")
	from := flag.String("from", "en", "язык источника")
	to := flag.String("to", "ru", "язык перевода")
	engine := flag.String("engine", "dict", "dict или api")
	dict := flag.String("dict", "data/dict_en_ru.txt", "словарь")
	glossary := flag.String("glossary", "data/glossary.txt", "глоссарий")
	logPath := flag.String("log", "data/translator.log", "журнал запросов")
	chunk := flag.Int("chunk", 450, "максимальный размер части, байт")
	retries := flag.Int("retries", 3, "число попыток запроса к API")
	flag.Parse()

	switch {
	case *engine != "dict" && *engine != "api":
		return errors.New("-engine: dict или api")
	case *chunk < 16 || *chunk > translate.MaxRequestBytes:
		return errors.New("-chunk: от 16 до 500 байт")
	case *retries < 1 || *retries > 10:
		return errors.New("-retries: от 1 до 10")
	case *input == *output:
		return errors.New("входной и выходной файлы совпадают")
	}
	lang, err := translate.ParseLanguages(*from, *to)
	if err != nil {
		return err
	}
	logFile, err := os.OpenFile(*logPath, os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0o644)
	if err != nil {
		return fmt.Errorf("не удалось открыть журнал %s", *logPath)
	}
	defer func() { _ = logFile.Close() }()

	// Сборка цепочки: конкретный компонент оборачивается декораторами.
	var t translate.Translator
	if *engine == "api" {
		api, err := translate.NewMyMemory(translate.DefaultBaseURL(), 15*time.Second)
		if err != nil {
			return err
		}
		if t, err = translate.NewRetry(api, *retries, 500*time.Millisecond); err != nil {
			return err
		}
	} else if t, err = translate.LoadDictionary(*dict); err != nil {
		return err
	}
	if t, err = translate.NewChunking(t, *chunk); err != nil {
		return err
	}
	terms, err := translate.LoadGlossary(*glossary)
	if err != nil {
		return err
	}
	t = &translate.Logging{Inner: translate.NewGlossary(t, terms), Out: logFile}
	cache := translate.NewCaching(t)
	t = cache

	doc, err := translate.LoadDocument(*input)
	if err != nil {
		return err
	}
	fmt.Println("Цепочка:", t.Describe())
	fmt.Printf("Документ %s: %d абзацев, %d байт\n", *input, len(doc.Paragraphs), doc.Bytes())
	result, err := doc.Translated(t, lang)
	if err != nil {
		return err
	}
	if err := result.Save(*output); err != nil {
		return err
	}
	fmt.Printf("Перевод %s сохранён в %s (%d байт)\n", lang.Key(), *output, result.Bytes())
	fmt.Printf("Кэш: попаданий %d, промахов %d\n", cache.Hits, cache.Misses)
	fmt.Printf("Журнал запросов: %s\n\n", *logPath)
	for i, p := range doc.Paragraphs {
		fmt.Printf("%s\n  => %s\n\n", p, result.Paragraphs[i])
	}
	return nil
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "Ошибка:", err)
		os.Exit(1)
	}
}
