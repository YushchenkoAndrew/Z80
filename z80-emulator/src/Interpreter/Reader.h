#pragma once

#include "src/Utils/Utils.h"
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <list>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Interpreter {

struct Origin {
  int32_t line = 0; 
  std::filesystem::path file;

  bool operator==(const Origin& o) const { return line == o.line && file == o.file; }
};

class Reader {
public:
  Reader(std::filesystem::path path, std::unordered_set<std::string> defined = {}) : defines(std::move(defined)) {
    if (!std::filesystem::exists(path = path.lexically_normal())) { printf("File '%s' not found\n", path.c_str()); return; }

    std::ifstream file(path); std::stringstream buffer;
    buffer << file.rdbuf(); file.close(); 

    auto dir = path.parent_path();
    source = buffer.str(); files.insert(path);

    const auto count = std::count(source.begin(), source.end(), '\n') + 1;
    for (int32_t i = 1; i <= count; i++) origins.push_back({ i, path });

    int32_t open = 0; // IFDEFs of this file that are true and wait for their ENDIF

    while (!isAtEnd()) {
      const int32_t started_at = curr;

      if (peek() == ';') { advance('\n'); continue; }
      if (match("INCLUDE")) {
        advance('"'); // find the file path
        const auto filepath = string(advance());

        // row of the merged text this directive sits on (0-based)
        const auto row = std::count(source.begin(), source.begin() + started_at, '\n');
        source.erase(started_at, curr - started_at);

        auto reader = Reader(dir / filepath, defines);
        for (auto& f : reader.files) files.insert(f);
        defines = reader.defines;

        // swap the directive's line for the included file's lines
        if (!reader.origins.empty()) {
          origins.erase(origins.begin() + row);
          origins.insert(origins.begin() + row, reader.origins.begin(), reader.origins.end());
          macros.insert(reader.macros.begin(), reader.macros.end());
        }

        source.insert(curr = started_at, reader.source);
        continue;
      }

      if (keyword("DEFINE") || keyword("UNDEFINE")) {
        const bool define = source[started_at] == 'D';
        whitespace(); const auto name = identifier();

        if (name.empty()) printf("%s needs a name\n", define ? "DEFINE" : "UNDEFINE");
        else if (define) defines.insert(name);
        else defines.erase(name);

        eraseLine(started_at);
        continue;
      }

      if (keyword("IFDEF") || keyword("IFNDEF")) {
        const bool ifdef = source[started_at + 2] == 'D';
        const bool wanted = condition() == ifdef; // IFNDEF is true when its condition is not

        eraseLine(started_at);
        if (wanted) open++; else skip();
        continue;
      }

      if (keyword("ENDIF")) {
        if (open > 0) open--; else printf("ENDIF without IFDEF\n");
        eraseLine(started_at);
        continue;
      }

      if (match("MACRO")) { position.push_back(started_at); continue; }
      if (match("ENDM")) {
        if (position.empty()) continue;

        const int32_t end_at = started_at; // start of '#end_macro'
        const int32_t begin  = position.back(); position.pop_back();
        const int32_t finish = curr;  // right after '#end_macro'

        curr = begin; match("MACRO");
        whitespace(); const auto name = identifier();
        const auto args = parameters();
        printf("%s\n", name.c_str());

        auto body = source.substr(curr, end_at - curr);
        body.erase(0, body.find_first_not_of("\r\n"));
        body.erase(body.find_last_not_of(" \t\r\n") + 1);
        macros[name] = { args, body };

        // keep the line count so `origins` stays aligned
        const auto lines = std::count(source.begin() + begin, source.begin() + finish, '\n');
        source.replace(begin, finish - begin, std::string(lines, '\n'));
        curr = begin + lines;
        continue;
      }

      advance();
    }

    if (open > 0) printf("IFDEF without ENDIF\n");
  }

  ~Reader() {}

private:
  std::string string(const char c) {
    const auto started_at = curr;
    while (peek() != c && !isAtEnd()) advance();

    if (peek() != c) return "";
    advance(); // closing quote

    return source.substr(started_at, curr - started_at - 1);
  }

  std::string identifier() {
    const auto started_at = curr;
    while (!isAtEnd() && Utils::IsAlphaDigit(source[curr])) advance();
    return source.substr(started_at, curr - started_at);
  }

  std::list<std::string> parameters() {
    std::list<std::string> args;

    while (!isAtEnd() && peek() != '\n' && peek() != ';') {
      whitespace(); const auto id = identifier();
      if (!id.empty()) args.push_back(id);

      whitespace();

      if (peek() == ',') advance();
      else if (id.empty()) break; // unexpected char: stop instead of spinning
    }

    return args;
  }

  // `word` at the start of a line (blanks before it are fine), and not the beginning of a longer word
  bool keyword(const std::string& word) {
    if (source.compare(curr, word.size(), word) != 0 || !atLineStart(curr)) return false;
    if (curr + word.size() < source.size() && Utils::IsAlphaDigit(source[curr + word.size()])) return false;

    curr += word.size();
    return true;
  }

  bool atLineStart(int32_t i) {
    while (i > 0 && (source[i - 1] == ' ' || source[i - 1] == '\t')) i--;
    return i == 0 || source[i - 1] == '\n';
  }

  // empties the rest of the line from `from` on (the line stays: `origins` goes by lines)
  void eraseLine(int32_t from) {
    const auto end = source.find('\n', from);
    source.erase(from, (end == std::string::npos ? source.size() : end) - from);
    curr = from;
  }

  // IFDEF was false: empties everything up to the ENDIF that closes it (nested IFDEFs are counted), the lines stay
  void skip() {
    int32_t depth = 1; size_t end = curr;

    while (end < source.size() && depth > 0) {
      const auto begin = end + 1;
      end = source.find('\n', begin); if (end == std::string::npos) end = source.size();

      auto word = source.find_first_not_of(" \t", begin), last = word;
      if (word >= end) continue;

      while (last < end && Utils::IsAlphaDigit(source[last])) last++;
      const auto name = source.substr(word, last - word);

      if (name == "IFDEF" || name == "IFNDEF") depth++;
      else if (name == "ENDIF") depth--;
    }

    if (depth > 0) printf("IFDEF without ENDIF\n");

    const auto lines = std::count(source.begin() + curr, source.begin() + end, '\n');
    source.replace(curr, end - curr, std::string(lines, '\n'));
  }

  // the rest of the line as a condition: names (true when DEFINEd, `IFDEF name` is the same as `name`) with ! ~ & ^ | && || and ( )
  bool condition() { return orOp() != 0; }

  int32_t orOp()  { auto v = andOp();    while (op("||")) { const auto r = andOp();    v = v || r; } return v; }
  int32_t andOp() { auto v = bitOr();    while (op("&&")) { const auto r = bitOr();    v = v && r; } return v; }
  int32_t bitOr() { auto v = bitXor();   while (op("|"))  { const auto r = bitXor();   v = v | r;  } return v; }
  int32_t bitXor(){ auto v = bitAnd();   while (op("^"))  { const auto r = bitAnd();   v = v ^ r;  } return v; }
  int32_t bitAnd(){ auto v = unary();    while (op("&"))  { const auto r = unary();    v = v & r;  } return v; }

  int32_t unary() {
    if (op("!")) return !unary();
    if (op("~")) return ~unary() & 1; // a name is 0 or 1: only the lowest bit counts
    if (op("(")) { const auto v = orOp(); op(")"); return v; }

    whitespace(); auto name = identifier();
    if (name == "IFDEF" || name == "IFNDEF") {
      const bool not_ = name == "IFNDEF";
      whitespace(); name = identifier();
      return defines.count(name) == 0 ? not_ : !not_;
    }

    return defines.count(name) > 0;
  }

  bool op(const std::string& s) {
    whitespace();
    if (source.compare(curr, s.size(), s) != 0) return false;

    const char next = curr + s.size() < source.size() ? source[curr + s.size()] : '\0';
    if ((s == "&" || s == "|") && next == s[0]) return false; // that is && or ||

    curr += s.size();
    return true;
  }

  inline bool match(std::string pattern) {
    const auto from = curr; // a word that only starts like the pattern ("IFDEF" and "INCLUDE") is not eaten
    for (const auto c : pattern) {
      if (peek() != c) { curr = from; return false; }
      advance();
    }

    return true;
  }

  inline const char advance() { return source[curr++]; }
  inline void advance(const char c) { while (!isAtEnd() && peek() != c) advance(); }
  inline void whitespace() { while (!isAtEnd() && (peek() == ' ' || peek() == '\t')) advance(); }
  inline const char peek() { return isAtEnd() ? '\0' : source[curr]; }
  inline bool isAtEnd() { return curr >= source.length(); }

public:
  int32_t curr = 0; // index of the src, which is pointing to the curr char
  std::string source;
  std::vector<Origin> origins; // origins[i] = where line i+1 of `source` came from
  std::unordered_set<std::filesystem::path> files;

  std::list<int32_t> position;
  std::unordered_set<std::string> defines; // DEFINEd names, they go on through INCLUDEs
  std::unordered_map<std::string, std::pair<std::list<std::string>, std::string>> macros;

};
};