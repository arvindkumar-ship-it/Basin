#include "model/config.h"

#include <charconv>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace basin {
namespace {

std::string_view trim(std::string_view s) {
  const auto first = s.find_first_not_of(" \t\r");
  if (first == std::string_view::npos) return {};
  return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

template <class Number>
bool parse_number(std::string_view text, Number& out) {
  Number parsed{};
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
  if (error != std::errc{} || end != text.data() + text.size()) return false;
  out = parsed;
  return true;
}

// Visitor that assigns to the one field matching (section, key).
class FieldSetter {
 public:
  FieldSetter(std::string_view section, std::string_view key, std::string_view value)
      : section_(section), key_(key), value_(value) {}

  template <class Section>
  void section(const char* name, Section& fields) {
    if (section_ == name) fields.visit(*this);
  }

  void operator()(const char* key, int& field) { assign_number(key, field); }
  void operator()(const char* key, std::uint64_t& field) { assign_number(key, field); }
  void operator()(const char* key, double& field) { assign_number(key, field); }

  void operator()(const char* key, bool& field) {
    if (key_ != key) return;
    found_ = true;
    if (value_ == "true") {
      field = true;
    } else if (value_ == "false") {
      field = false;
    } else {
      bad_value("true or false");
    }
  }

  void operator()(const char* key, std::string& field) {
    if (key_ != key) return;
    found_ = true;
    std::string_view v = value_;
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
    field = std::string(v);
  }

  bool found() const { return found_; }

 private:
  template <class Number>
  void assign_number(const char* key, Number& field) {
    if (key_ != key) return;
    found_ = true;
    if (!parse_number(value_, field)) bad_value("a number");
  }

  [[noreturn]] void bad_value(const char* expected) const {
    throw std::runtime_error(std::string(section_) + "." + std::string(key_) + ": expected " + expected +
                             ", got '" + std::string(value_) + "'");
  }

  std::string_view section_, key_, value_;
  bool found_ = false;
};

class FieldDumper {
 public:
  template <class Section>
  void section(const char* name, Section& group) {
    prefix_ = std::string(name) + ".";
    group.visit(*this);
  }

  void operator()(const char* key, const bool& field) { add(key, field ? "true" : "false"); }
  void operator()(const char* key, const std::string& field) { add(key, field); }
  template <class Number>
  void operator()(const char* key, const Number& field) {
    std::ostringstream text;
    text.precision(12);
    text << field;
    add(key, text.str());
  }

  std::vector<std::pair<std::string, std::string>> fields;

 private:
  void add(const char* key, std::string value) { fields.emplace_back(prefix_ + key, std::move(value)); }
  std::string prefix_;
};

}  // namespace

void set_field(Scenario& scenario, std::string_view dotted_key, std::string_view value) {
  const auto dot = dotted_key.find('.');
  if (dot == std::string_view::npos) {
    throw std::runtime_error("'" + std::string(dotted_key) + "': expected section.key");
  }
  FieldSetter setter(dotted_key.substr(0, dot), dotted_key.substr(dot + 1), trim(value));
  scenario.visit(setter);
  if (!setter.found()) throw std::runtime_error("unknown setting '" + std::string(dotted_key) + "'");
}

Scenario load_scenario(const std::string& path) {
  std::ifstream file(path);
  if (!file) throw std::runtime_error("cannot open scenario file '" + path + "'");

  Scenario scenario;
  std::string section;
  std::string raw;
  for (int line_number = 1; std::getline(file, raw); ++line_number) {
    std::string_view line = raw;
    // A '#' starts a comment unless it is inside a quoted string.
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
      if (line[i] == '"') quoted = !quoted;
      if (line[i] == '#' && !quoted) {
        line = line.substr(0, i);
        break;
      }
    }
    line = trim(line);
    if (line.empty()) continue;

    try {
      if (line.front() == '[') {
        if (line.back() != ']') throw std::runtime_error("unterminated section header");
        section = std::string(trim(line.substr(1, line.size() - 2)));
        continue;
      }
      const auto equals = line.find('=');
      if (equals == std::string_view::npos) throw std::runtime_error("expected key = value");
      const std::string key = section + "." + std::string(trim(line.substr(0, equals)));
      set_field(scenario, key, line.substr(equals + 1));
    } catch (const std::runtime_error& error) {
      throw std::runtime_error(path + ":" + std::to_string(line_number) + ": " + error.what());
    }
  }
  return scenario;
}

std::vector<std::pair<std::string, std::string>> dump_fields(Scenario& scenario) {
  FieldDumper dumper;
  scenario.visit(dumper);
  return std::move(dumper.fields);
}

}  // namespace basin
