#include "document.h"

#include <fstream>
#include <sstream>
#include <stdexcept>

namespace lr5 {

TextDocument::TextDocument(std::vector<std::string> paragraphs) : paragraphs_(std::move(paragraphs)) {}

TextDocument TextDocument::load(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("не удалось открыть " + path);
    std::vector<std::string> paragraphs;
    std::string line, current;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find_first_not_of(" \t") == std::string::npos) {
            if (!current.empty()) paragraphs.push_back(std::move(current));
            current.clear();
            continue;
        }
        if (!current.empty()) current += '\n';
        current += line;
    }
    if (!current.empty()) paragraphs.push_back(std::move(current));
    if (paragraphs.empty()) throw std::runtime_error("документ пуст: " + path);
    return TextDocument(std::move(paragraphs));
}

TextDocument TextDocument::translated(ITranslator& translator, const LanguagePair& languages) const {
    std::vector<std::string> out;
    out.reserve(paragraphs_.size());
    for (const auto& p : paragraphs_) out.push_back(translator.translate(p, languages));
    return TextDocument(std::move(out));
}

void TextDocument::save(const std::string& path) const {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("не удалось создать " + path);
    for (std::size_t i = 0; i < paragraphs_.size(); ++i) {
        if (i > 0) out << "\n\n";
        out << paragraphs_[i];
    }
    out << '\n';
    if (!out) throw std::runtime_error("ошибка записи " + path);
}

std::size_t TextDocument::bytes() const {
    std::size_t n = 0;
    for (const auto& p : paragraphs_) n += p.size();
    return n;
}

}  // namespace lr5
