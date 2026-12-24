#include "base/package_api.h"

#include <nlohmann/json.hpp>

#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

using json = nlohmann::json;

namespace {

bool is_undefined(const svalue_t *sv) {
  return sv->type == T_NUMBER && sv->subtype == T_UNDEFINED && sv->u.number == 0;
}

struct visit_key_t {
  unsigned short type;
  const void *ptr;

  bool operator==(const visit_key_t &other) const {
    return type == other.type && ptr == other.ptr;
  }
};

struct visit_key_hash_t {
  size_t operator()(const visit_key_t &key) const {
    auto type_hash = std::hash<unsigned short>{}(key.type);
    auto ptr_hash = std::hash<const void *>{}(key.ptr);
    return type_hash ^ (ptr_hash + 0x9e3779b9 + (type_hash << 6) + (type_hash >> 2));
  }
};

visit_key_t visit_key(unsigned short type, const void *ptr) { return {type, ptr}; }

json svalue_to_json_compat(const svalue_t *sv, std::unordered_set<visit_key_t, visit_key_hash_t> &seen) {
  if (is_undefined(sv)) {
    return nullptr;
  }

  switch (sv->type) {
    case T_NUMBER:
      return sv->u.number;
    case T_REAL:
      return sv->u.real;
    case T_STRING:
      return std::string(sv->u.string, SVALUE_STRLEN(sv));
    case T_ARRAY: {
      auto key = visit_key(T_ARRAY, sv->u.arr);
      if (seen.find(key) != seen.end()) {
        return nullptr;
      }
      seen.insert(key);
      json out = json::array();
      for (int i = 0; i < sv->u.arr->size; i++) {
        out.push_back(svalue_to_json_compat(&sv->u.arr->item[i], seen));
      }
      seen.erase(key);
      return out;
    }
    case T_MAPPING: {
      auto key = visit_key(T_MAPPING, sv->u.map);
      if (seen.find(key) != seen.end()) {
        return nullptr;
      }
      seen.insert(key);
      json out = json::object();
      for (unsigned int i = 0; i <= sv->u.map->table_size; i++) {
        for (auto *node = sv->u.map->table[i]; node; node = node->next) {
          auto *map_key = &node->values[0];
          if (map_key->type != T_STRING) {
            continue;
          }
          out[std::string(map_key->u.string, SVALUE_STRLEN(map_key))] =
              svalue_to_json_compat(&node->values[1], seen);
        }
      }
      seen.erase(key);
      return out;
    }
    default:
      return nullptr;
  }
}

vm::Value json_to_svalue_compat(const json &value) {
  if (value.is_null()) {
    return 0;
  }

  if (value.is_boolean()) {
    return value.get<bool>() ? 1 : 0;
  }

  if (value.is_number_unsigned()) {
    auto number = value.get<uint64_t>();
    if (number > static_cast<uint64_t>(std::numeric_limits<LPC_INT>::max())) {
      throw std::runtime_error("Unsigned integer exceeds LPC_INT range");
    }
    return static_cast<LPC_INT>(number);
  }

  if (value.is_number_integer()) {
    return value.get<LPC_INT>();
  }

  if (value.is_number_float()) {
    return value.get<LPC_FLOAT>();
  }

  if (value.is_string()) {
    auto text = value.get<std::string>();
    return vm::Value::str_copy(text.c_str());
  }

  if (value.is_array()) {
    auto result = vm::Value::refed(allocate_array(value.size()));
    for (int i = 0; i < value.size(); i++) {
      auto item = json_to_svalue_compat(value[i]);
      assign_svalue_no_free(&result->u.arr->item[i], item.get());
    }
    return result;
  }

  if (value.is_object()) {
    auto keys = vm::Value::refed(allocate_array(value.size()));
    auto vals = vm::Value::refed(allocate_array(value.size()));
    int idx = 0;

    for (auto it = value.begin(); it != value.end(); ++it) {
      auto key = vm::Value::str_copy(it.key().c_str());
      auto val = json_to_svalue_compat(it.value());
      assign_svalue_no_free(&keys->u.arr->item[idx], key.get());
      assign_svalue_no_free(&vals->u.arr->item[idx], val.get());
      idx++;
    }

    return vm::Value::refed(mkmapping(keys->u.arr, vals->u.arr));
  }

  return 0;
}

}  // namespace

#ifdef F_JSON_DECODE
vm::Value f_json_decode(vm::EfunArgs&, vm::StringArg source) {
  std::string input(source.view());
  if (input.empty()) {
    return 0;
  }

  try {
    auto parsed = json::parse(input);
    return json_to_svalue_compat(parsed);
  } catch (const std::exception &e) {
    error("json_decode error: %s\n", e.what());
  }
}
#endif

#ifdef F_JSON_ENCODE
vm::Value f_json_encode(vm::EfunArgs&, vm::Arg value) {
  try {
    std::unordered_set<visit_key_t, visit_key_hash_t> seen;
    auto dumped = svalue_to_json_compat(value.sv(), seen).dump();
    return vm::Value::str_copy(dumped.c_str());
  } catch (const std::exception &e) {
    error("json_encode error: %s\n", e.what());
  }
}
#endif

#ifdef F_JSON_FORMAT
vm::Value f_json_format(vm::EfunArgs&, vm::StringArg source, std::optional<LPC_INT> requested_indent) {
  int indent = 2;
  std::string input(source.view());

  if (requested_indent) {
    indent = *requested_indent;
    if (indent <= 0) {
      indent = 2;
    }
  }

  try {
    auto formatted = json::parse(input).dump(indent);
    return vm::Value::str_copy(formatted.c_str());
  } catch (const std::exception &e) {
    error("json_format error: %s\n", e.what());
  }
}
#endif
