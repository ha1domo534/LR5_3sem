#pragma once

// Компонент паттерна «Декоратор»: общий интерфейс всех переводчиков.
// Конкретные компоненты — DictionaryTranslator (офлайн-словарь) и MyMemoryTranslator
// (Translate API). Декораторы (decorators.h) реализуют этот же интерфейс и добавляют
// поведение, не меняя переводчики: разбиение на части, кэш, повторы, глоссарий, журнал.

#include <map>
#include <memory>
#include <stdexcept>
#include <string>

namespace lr5 {

// Делает заглавной первую букву UTF-8 строки (латиница и кириллица).
std::string capitalizeFirst(std::string text);

// Пара языков: коды ISO 639-1 (en, ru, de...).
struct LanguagePair {
    std::string from;
    std::string to;

    static LanguagePair parse(const std::string& from, const std::string& to);   // проверяет коды
    [[nodiscard]] std::string key() const { return from + "|" + to; }
};

// Ошибка перевода. retryable — временная ли ошибка (сеть, перегрузка сервиса).
class TranslationError : public std::runtime_error {
public:
    TranslationError(const std::string& message, bool retryable)
        : std::runtime_error(message), retryable_(retryable) {}
    [[nodiscard]] bool retryable() const noexcept { return retryable_; }

private:
    bool retryable_;
};

class ITranslator {
public:
    ITranslator() = default;
    ITranslator(const ITranslator&) = delete;
    ITranslator& operator=(const ITranslator&) = delete;
    virtual ~ITranslator() = default;

    virtual std::string translate(const std::string& text, const LanguagePair& languages) = 0;
    [[nodiscard]] virtual std::string description() const = 0;   // цепочка обёрток для вывода
};

// Офлайн-переводчик по словарю: слово за словом, с сохранением регистра первой буквы
// и знаков препинания. Неизвестные слова остаются без изменений, перевод «-» удаляет слово.
class DictionaryTranslator final : public ITranslator {
public:
    // Файл: строки «слово_источник = перевод», язык — по заголовку «# en|ru».
    static std::unique_ptr<DictionaryTranslator> fromFile(const std::string& path);
    DictionaryTranslator(std::string languageKey, std::map<std::string, std::string> words);

    std::string translate(const std::string& text, const LanguagePair& languages) override;
    [[nodiscard]] std::string description() const override;

private:
    std::string languageKey_;
    std::map<std::string, std::string> words_;
};

// Клиент Translate API сервиса MyMemory (https://mymemory.translated.net).
// Запрос: GET <base>/get?q=<текст>&langpair=<from>|<to>, ответ — JSON с полем
// responseData.translatedText. Бесплатный доступ ограничен 500 байтами на запрос.
class MyMemoryTranslator final : public ITranslator {
public:
    // baseUrl по умолчанию — переменная окружения TRANSLATE_API_URL или https://api.mymemory.translated.net
    explicit MyMemoryTranslator(std::string baseUrl = defaultBaseUrl(), long timeoutSeconds = 15);

    std::string translate(const std::string& text, const LanguagePair& languages) override;
    [[nodiscard]] std::string description() const override;

    static std::string defaultBaseUrl();
    static std::string urlEncode(const std::string& text);
    // Разбор ответа API: текст перевода или исключение с сообщением сервиса.
    static std::string parseResponse(const std::string& json);

    static constexpr std::size_t kMaxRequestBytes = 500;

private:
    std::string baseUrl_;
    long timeoutSeconds_;
};

}  // namespace lr5
