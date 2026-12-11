#pragma once

// Декораторы паттерна «Декоратор». Каждый хранит указатель на обёрнутый ITranslator,
// сам является ITranslator и добавляет одну обязанность. Обёртки комбинируются в любом
// порядке во время выполнения, например:
//   Logging(Cache(Glossary(Chunking(Retry(MyMemory)))))

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include "translator.h"

namespace lr5 {

// Базовый декоратор: по умолчанию просто делегирует вызов обёрнутому объекту.
class TranslatorDecorator : public ITranslator {
public:
    explicit TranslatorDecorator(std::unique_ptr<ITranslator> inner);

    std::string translate(const std::string& text, const LanguagePair& languages) override;
    [[nodiscard]] std::string description() const override;

protected:
    [[nodiscard]] ITranslator& inner() const { return *inner_; }
    [[nodiscard]] std::string wrap(const std::string& name) const;   // "Name(inner)"

private:
    std::unique_ptr<ITranslator> inner_;
};

// Разбивает текст на части не длиннее maxBytes по границам предложений и слов
// (не разрезая символы UTF-8), переводит каждую часть отдельно и склеивает.
// Нужен из-за ограничения API на длину запроса.
class ChunkingDecorator final : public TranslatorDecorator {
public:
    ChunkingDecorator(std::unique_ptr<ITranslator> inner, std::size_t maxBytes);
    std::string translate(const std::string& text, const LanguagePair& languages) override;
    [[nodiscard]] std::string description() const override;

    static std::vector<std::string> split(const std::string& text, std::size_t maxBytes);

private:
    std::size_t maxBytes_;
};

// Запоминает переводы (ключ: пара языков + текст): повторные фрагменты не тратят
// лимит запросов к API.
class CachingDecorator final : public TranslatorDecorator {
public:
    using TranslatorDecorator::TranslatorDecorator;
    std::string translate(const std::string& text, const LanguagePair& languages) override;
    [[nodiscard]] std::string description() const override;

    [[nodiscard]] std::size_t hits() const { return hits_; }
    [[nodiscard]] std::size_t misses() const { return misses_; }

private:
    std::map<std::string, std::string> cache_;
    std::size_t hits_ = 0;
    std::size_t misses_ = 0;
};

// Повторяет запрос при временных ошибках (TranslationError::retryable) с
// экспоненциальной задержкой. Постоянные ошибки пробрасываются сразу.
class RetryDecorator final : public TranslatorDecorator {
public:
    using Sleeper = std::function<void(std::chrono::milliseconds)>;
    RetryDecorator(std::unique_ptr<ITranslator> inner, int attempts,
                   std::chrono::milliseconds firstDelay, Sleeper sleeper = defaultSleeper());
    std::string translate(const std::string& text, const LanguagePair& languages) override;
    [[nodiscard]] std::string description() const override;

    static Sleeper defaultSleeper();

private:
    int attempts_;
    std::chrono::milliseconds firstDelay_;
    Sleeper sleeper_;
};

// Терминологический глоссарий: заданные термины переводятся строго определённым
// образом. Перед переводом термины заменяются защищёнными метками, после — подставляется
// перевод из глоссария.
class GlossaryDecorator final : public TranslatorDecorator {
public:
    GlossaryDecorator(std::unique_ptr<ITranslator> inner, std::map<std::string, std::string> terms);
    // Файл: строки «термин = перевод».
    static std::map<std::string, std::string> loadTerms(const std::string& path);

    std::string translate(const std::string& text, const LanguagePair& languages) override;
    [[nodiscard]] std::string description() const override;

private:
    std::vector<std::pair<std::string, std::string>> terms_;   // длинные термины первыми
};

// Пишет в журнал время, размер запроса и результат каждого вызова.
class LoggingDecorator final : public TranslatorDecorator {
public:
    LoggingDecorator(std::unique_ptr<ITranslator> inner, std::ostream& log);
    std::string translate(const std::string& text, const LanguagePair& languages) override;
    [[nodiscard]] std::string description() const override;

private:
    std::ostream& log_;
    std::size_t calls_ = 0;
};

}  // namespace lr5
