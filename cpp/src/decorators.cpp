#include "decorators.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <thread>

namespace lr5 {

namespace {

std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool isContinuation(unsigned char c) { return (c & 0xC0) == 0x80; }

// Делит строку на предложения, сохраняя пробелы после знака конца предложения.
std::vector<std::string> sentences(const std::string& text) {
    std::vector<std::string> out;
    std::string current;
    for (std::size_t i = 0; i < text.size(); ++i) {
        current += text[i];
        const bool end = text[i] == '.' || text[i] == '!' || text[i] == '?' || text[i] == '\n';
        if (end && (i + 1 == text.size() || std::isspace(static_cast<unsigned char>(text[i + 1])) != 0)) {
            while (i + 1 < text.size() && std::isspace(static_cast<unsigned char>(text[i + 1])) != 0) current += text[++i];
            out.push_back(std::move(current));
            current.clear();
        }
    }
    if (!current.empty()) out.push_back(std::move(current));
    return out;
}

// Режет слишком длинный фрагмент по пробелам, а слово без пробелов — по границе символа UTF-8.
void splitLong(const std::string& piece, std::size_t maxBytes, std::vector<std::string>& out) {
    std::size_t pos = 0;
    while (piece.size() - pos > maxBytes) {
        std::size_t cut = piece.rfind(' ', pos + maxBytes - 1);
        if (cut == std::string::npos || cut < pos) {
            cut = pos + maxBytes;
            while (cut > pos && isContinuation(static_cast<unsigned char>(piece[cut]))) --cut;
        } else {
            ++cut;   // пробел остаётся в конце первой части
        }
        out.push_back(piece.substr(pos, cut - pos));
        pos = cut;
    }
    if (pos < piece.size()) out.push_back(piece.substr(pos));
}

bool wordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '\''; }

std::string lowerAscii(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

// ---------------- TranslatorDecorator ----------------

TranslatorDecorator::TranslatorDecorator(std::unique_ptr<ITranslator> inner) : inner_(std::move(inner)) {
    if (!inner_) throw std::invalid_argument("декоратору нужен обёрнутый переводчик");
}

std::string TranslatorDecorator::translate(const std::string& text, const LanguagePair& languages) {
    return inner_->translate(text, languages);
}

std::string TranslatorDecorator::description() const { return inner_->description(); }

std::string TranslatorDecorator::wrap(const std::string& name) const {
    return name + "(" + inner_->description() + ")";
}

// ---------------- ChunkingDecorator ----------------

ChunkingDecorator::ChunkingDecorator(std::unique_ptr<ITranslator> inner, std::size_t maxBytes)
    : TranslatorDecorator(std::move(inner)), maxBytes_(maxBytes) {
    if (maxBytes_ < 8) throw std::invalid_argument("слишком маленький размер части");
}

std::vector<std::string> ChunkingDecorator::split(const std::string& text, std::size_t maxBytes) {
    std::vector<std::string> pieces;
    for (const auto& s : sentences(text)) {
        if (s.size() <= maxBytes) pieces.push_back(s);
        else splitLong(s, maxBytes, pieces);
    }
    std::vector<std::string> chunks;
    std::string current;
    for (const auto& p : pieces) {
        if (!current.empty() && current.size() + p.size() > maxBytes) {
            chunks.push_back(std::move(current));
            current.clear();
        }
        current += p;
    }
    if (!current.empty()) chunks.push_back(std::move(current));
    return chunks;
}

std::string ChunkingDecorator::translate(const std::string& text, const LanguagePair& languages) {
    std::string out;
    for (const auto& chunk : split(text, maxBytes_)) {
        const auto b = chunk.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) {
            out += chunk;
            continue;
        }
        const auto e = chunk.find_last_not_of(" \t\r\n") + 1;
        out += chunk.substr(0, b);
        out += inner().translate(chunk.substr(b, e - b), languages);
        out += chunk.substr(e);
    }
    return out;
}

std::string ChunkingDecorator::description() const {
    return wrap("Chunking≤" + std::to_string(maxBytes_));
}

// ---------------- CachingDecorator ----------------

std::string CachingDecorator::translate(const std::string& text, const LanguagePair& languages) {
    const std::string key = languages.key() + '\n' + text;
    if (const auto it = cache_.find(key); it != cache_.end()) {
        ++hits_;
        return it->second;
    }
    ++misses_;
    std::string result = inner().translate(text, languages);
    cache_.emplace(key, result);
    return result;
}

std::string CachingDecorator::description() const { return wrap("Cache"); }

// ---------------- RetryDecorator ----------------

RetryDecorator::RetryDecorator(std::unique_ptr<ITranslator> inner, int attempts,
                               std::chrono::milliseconds firstDelay, Sleeper sleeper)
    : TranslatorDecorator(std::move(inner)), attempts_(attempts), firstDelay_(firstDelay), sleeper_(std::move(sleeper)) {
    if (attempts_ < 1) throw std::invalid_argument("число попыток должно быть не меньше 1");
}

RetryDecorator::Sleeper RetryDecorator::defaultSleeper() {
    return [](std::chrono::milliseconds d) { std::this_thread::sleep_for(d); };
}

std::string RetryDecorator::translate(const std::string& text, const LanguagePair& languages) {
    auto delay = firstDelay_;
    for (int attempt = 1;; ++attempt) {
        try {
            return inner().translate(text, languages);
        } catch (const TranslationError& e) {
            if (!e.retryable() || attempt >= attempts_) throw;
            sleeper_(delay);
            delay *= 2;
        }
    }
}

std::string RetryDecorator::description() const { return wrap("Retry×" + std::to_string(attempts_)); }

// ---------------- GlossaryDecorator ----------------

GlossaryDecorator::GlossaryDecorator(std::unique_ptr<ITranslator> inner, std::map<std::string, std::string> terms)
    : TranslatorDecorator(std::move(inner)) {
    for (auto& [term, translation] : terms) terms_.emplace_back(lowerAscii(term), translation);
    std::stable_sort(terms_.begin(), terms_.end(),
                     [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
}

std::map<std::string, std::string> GlossaryDecorator::loadTerms(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("не удалось открыть глоссарий " + path);
    std::map<std::string, std::string> terms;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) throw std::runtime_error(path + ": строка без '=': " + line);
        terms[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return terms;
}

std::string GlossaryDecorator::translate(const std::string& text, const LanguagePair& languages) {
    // 1. Термины -> метки {0}, {1}... (целые слова, без учёта регистра).
    std::string marked;
    std::vector<std::size_t> used;
    const std::string lower = lowerAscii(text);
    std::size_t i = 0;
    while (i < text.size()) {
        bool replaced = false;
        if (i == 0 || !wordChar(text[i - 1])) {
            for (std::size_t t = 0; t < terms_.size(); ++t) {
                const auto& term = terms_[t].first;
                const std::size_t end = i + term.size();
                if (lower.compare(i, term.size(), term) == 0 && (end == text.size() || !wordChar(text[end]))) {
                    marked += "{" + std::to_string(used.size()) + "}";
                    used.push_back(t);
                    i = end;
                    replaced = true;
                    break;
                }
            }
        }
        if (!replaced) marked += text[i++];
    }
    if (used.empty()) return inner().translate(text, languages);

    // 2. Перевод текста с метками и 3. подстановка перевода терминов.
    std::string result = inner().translate(marked, languages);
    for (std::size_t k = 0; k < used.size(); ++k) {
        const std::string tag = "{" + std::to_string(k) + "}";
        const auto pos = result.find(tag);
        if (pos == std::string::npos) continue;
        // В начале предложения термин пишется с заглавной буквы.
        const auto before = result.find_last_not_of(" \n", pos == 0 ? std::string::npos : pos - 1);
        const bool sentenceStart = pos == 0 || before == std::string::npos ||
                                   std::string(".!?").find(result[before]) != std::string::npos;
        const auto& translation = terms_[used[k]].second;
        result.replace(pos, tag.size(), sentenceStart ? capitalizeFirst(translation) : translation);
    }
    return result;
}

std::string GlossaryDecorator::description() const {
    return wrap("Glossary[" + std::to_string(terms_.size()) + "]");
}

// ---------------- LoggingDecorator ----------------

LoggingDecorator::LoggingDecorator(std::unique_ptr<ITranslator> inner, std::ostream& log)
    : TranslatorDecorator(std::move(inner)), log_(log) {}

std::string LoggingDecorator::translate(const std::string& text, const LanguagePair& languages) {
    const auto number = ++calls_;
    const auto start = std::chrono::steady_clock::now();
    auto elapsed = [&] {
        std::ostringstream ms;
        ms << std::fixed << std::setprecision(3)
           << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return ms.str();
    };
    try {
        std::string result = inner().translate(text, languages);
        log_ << "[" << number << "] " << languages.key() << " " << text.size() << " Б -> " << result.size()
             << " Б, " << elapsed() << " мс\n";
        return result;
    } catch (const std::exception& e) {
        log_ << "[" << number << "] " << languages.key() << " " << text.size() << " Б: ОШИБКА " << e.what() << ", "
             << elapsed() << " мс\n";
        throw;
    }
}

std::string LoggingDecorator::description() const { return wrap("Logging"); }

}  // namespace lr5
