#include "translator.h"

#include <curl/curl.h>

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>

namespace lr5 {

namespace {

std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool isAsciiAlpha(unsigned char c) { return std::isalpha(c) != 0; }

std::string lowerAscii(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

std::string capitalizeFirst(std::string s) {
    if (s.empty()) return s;
    auto* p = reinterpret_cast<unsigned char*>(s.data());
    if (p[0] < 0x80) {
        p[0] = static_cast<unsigned char>(std::toupper(p[0]));
    } else if (s.size() >= 2 && p[0] == 0xD0 && p[1] >= 0xB0 && p[1] <= 0xBF) {   // а..п
        p[1] = static_cast<unsigned char>(p[1] - 0x20);
    } else if (s.size() >= 2 && p[0] == 0xD1 && p[1] >= 0x80 && p[1] <= 0x8F) {   // р..я
        p[0] = 0xD0;
        p[1] = static_cast<unsigned char>(p[1] + 0x20);
    } else if (s.size() >= 2 && p[0] == 0xD1 && p[1] == 0x91) {                     // ё
        p[0] = 0xD0;
        p[1] = 0x81;
    }
    return s;
}

namespace {

void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Читает JSON-строку, начиная с открывающей кавычки в позиции pos.
std::string readJsonString(const std::string& json, std::size_t pos) {
    if (pos >= json.size() || json[pos] != '"') throw TranslationError("некорректный JSON", false);
    std::string out;
    for (std::size_t i = pos + 1; i < json.size(); ++i) {
        const char c = json[i];
        if (c == '"') return out;
        if (c != '\\') {
            out += c;
            continue;
        }
        if (++i >= json.size()) break;
        switch (json[i]) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                auto hex = [&](std::size_t at) {
                    if (at + 4 > json.size()) throw TranslationError("некорректный JSON", false);
                    return static_cast<unsigned>(std::stoul(json.substr(at, 4), nullptr, 16));
                };
                unsigned cp = hex(i + 1);
                i += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < json.size() && json[i + 1] == '\\' && json[i + 2] == 'u') {
                    const unsigned low = hex(i + 3);
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    i += 6;
                }
                appendUtf8(out, cp);
                break;
            }
            default: out += json[i];   // \" \\ \/
        }
    }
    throw TranslationError("некорректный JSON: незакрытая строка", false);
}

// Значение поля "name": строка или число (как текст); пусто, если поля нет.
std::string jsonField(const std::string& json, const std::string& name) {
    const auto key = json.find("\"" + name + "\"");
    if (key == std::string::npos) return {};
    auto pos = json.find(':', key);
    if (pos == std::string::npos) return {};
    pos = json.find_first_not_of(" \t\r\n", pos + 1);
    if (pos == std::string::npos) return {};
    if (json[pos] == '"') return readJsonString(json, pos);
    const auto end = json.find_first_of(",}", pos);
    return trim(json.substr(pos, end - pos));
}

std::size_t collect(char* data, std::size_t size, std::size_t count, void* userdata) {
    static_cast<std::string*>(userdata)->append(data, size * count);
    return size * count;
}

void initCurl() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

}  // namespace

LanguagePair LanguagePair::parse(const std::string& from, const std::string& to) {
    auto valid = [](const std::string& code) {
        return code.size() == 2 && isAsciiAlpha(code[0]) && isAsciiAlpha(code[1]);
    };
    if (!valid(from) || !valid(to)) throw std::invalid_argument("код языка — две латинские буквы (en, ru, de)");
    if (lowerAscii(from) == lowerAscii(to)) throw std::invalid_argument("языки источника и перевода совпадают");
    return {lowerAscii(from), lowerAscii(to)};
}

// ---------------- DictionaryTranslator ----------------

DictionaryTranslator::DictionaryTranslator(std::string languageKey, std::map<std::string, std::string> words)
    : languageKey_(std::move(languageKey)), words_(std::move(words)) {}

std::unique_ptr<DictionaryTranslator> DictionaryTranslator::fromFile(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("не удалось открыть словарь " + path);
    std::string line, key;
    std::map<std::string, std::string> words;
    int number = 0;
    while (std::getline(in, line)) {
        ++number;
        line = trim(line);
        if (line.empty()) continue;
        if (line[0] == '#') {
            if (key.empty()) key = trim(line.substr(1));
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) throw std::runtime_error(path + ":" + std::to_string(number) + ": нет '='");
        const auto word = lowerAscii(trim(line.substr(0, eq)));
        const auto translation = trim(line.substr(eq + 1));
        if (word.empty() || translation.empty()) throw std::runtime_error(path + ":" + std::to_string(number) + ": пустое слово");
        words[word] = translation;
    }
    if (key.size() != 5 || key[2] != '|') throw std::runtime_error(path + ": нет заголовка вида '# en|ru'");
    return std::make_unique<DictionaryTranslator>(key, std::move(words));
}

std::string DictionaryTranslator::translate(const std::string& text, const LanguagePair& languages) {
    if (languages.key() != languageKey_)
        throw TranslationError("словарь поддерживает только " + languageKey_, false);
    std::string out;
    std::size_t i = 0;
    bool capitalizeNext = false;   // выброшенное слово стояло в начале предложения
    while (i < text.size()) {
        if (!isAsciiAlpha(static_cast<unsigned char>(text[i]))) {
            if (text[i] != ' ') capitalizeNext = false;
            out += text[i++];
            continue;
        }
        std::size_t j = i;
        while (j < text.size() && (isAsciiAlpha(static_cast<unsigned char>(text[j])) || text[j] == '\'')) ++j;
        const std::string word = text.substr(i, j - i);
        const auto it = words_.find(lowerAscii(word));
        const bool upper = capitalizeNext || std::isupper(static_cast<unsigned char>(word[0])) != 0;
        capitalizeNext = false;
        if (it == words_.end()) {
            out += upper ? capitalizeFirst(word) : word;
        } else if (it->second == "-") {   // служебное слово без перевода (артикль, связка)
            capitalizeNext = upper;
            if (j < text.size() && text[j] == ' ') ++j;
        } else {
            out += upper ? capitalizeFirst(it->second) : it->second;
        }
        i = j;
    }
    return out;
}

std::string DictionaryTranslator::description() const {
    return "Dictionary[" + languageKey_ + ", " + std::to_string(words_.size()) + " слов]";
}

// ---------------- MyMemoryTranslator ----------------

MyMemoryTranslator::MyMemoryTranslator(std::string baseUrl, long timeoutSeconds)
    : baseUrl_(std::move(baseUrl)), timeoutSeconds_(timeoutSeconds) {
    while (!baseUrl_.empty() && baseUrl_.back() == '/') baseUrl_.pop_back();
    if (baseUrl_.rfind("http://", 0) != 0 && baseUrl_.rfind("https://", 0) != 0)
        throw std::invalid_argument("адрес API должен начинаться с http:// или https://");
}

std::string MyMemoryTranslator::defaultBaseUrl() {
    const char* env = std::getenv("TRANSLATE_API_URL");
    return env != nullptr && *env != '\0' ? env : "https://api.mymemory.translated.net";
}

std::string MyMemoryTranslator::urlEncode(const std::string& text) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : text) {
        if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0F];
        }
    }
    return out;
}

std::string MyMemoryTranslator::parseResponse(const std::string& json) {
    const std::string status = jsonField(json, "responseStatus");
    if (status.empty()) throw TranslationError("ответ API без responseStatus", false);
    if (status != "200") {
        const std::string details = jsonField(json, "responseDetails");
        const bool retryable = status == "429" || status.front() == '5';
        throw TranslationError("API вернул " + status + ": " + details, retryable);
    }
    return jsonField(json, "translatedText");
}

std::string MyMemoryTranslator::translate(const std::string& text, const LanguagePair& languages) {
    if (text.size() > kMaxRequestBytes)
        throw TranslationError("запрос длиннее " + std::to_string(kMaxRequestBytes) + " байт", false);
    if (trim(text).empty()) return text;

    initCurl();
    CURL* curl = curl_easy_init();
    if (curl == nullptr) throw TranslationError("curl_easy_init", true);
    const std::string url = baseUrl_ + "/get?q=" + urlEncode(text) + "&langpair=" + urlEncode(languages.key());
    std::string body;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSeconds_);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "lr5-translator/1.0");
    const CURLcode code = curl_easy_perform(curl);
    long http = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
    curl_easy_cleanup(curl);

    if (code != CURLE_OK) throw TranslationError(std::string("сеть: ") + curl_easy_strerror(code), true);
    if (http == 429 || http >= 500) throw TranslationError("HTTP " + std::to_string(http), true);
    if (http != 200) throw TranslationError("HTTP " + std::to_string(http), false);
    return parseResponse(body);
}

std::string MyMemoryTranslator::description() const { return "MyMemoryAPI[" + baseUrl_ + "]"; }

}  // namespace lr5
