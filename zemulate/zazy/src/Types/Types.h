#pragma once
#include "../Utils/Utils.h"

namespace Zazy {

struct Type;

struct Member {
  std::string name;
  Type* type;
  uint32_t offset;
  bool anon = false;             // unnamed struct / union member (C11): its members are reachable through the parent
  uint8_t bitWidth = 0;          // bit-field: width in bits (0 = an ordinary member); `offset` / `type` describe the storage unit holding it
  uint8_t bitOff = 0;            // bit-field: position of the lowest bit inside the unit
};

struct StructDef {
  std::string tag;
  std::vector<Member> members;
  uint32_t size = 0;
  bool complete = false;
  bool hasBits = false;          // has a bit-field member
  bool isUnion = false;          // every member starts at offset 0, size is the largest member

  const Member* find(const std::string& name) const {
    for (auto& m : members) if (m.name == name) return &m;
    return nullptr;
  }
};

/**
 * Only the types the Z80 is happy with: void, 8/16 bit integers, float_16t / float_24t, pointers, arrays, structs.
 * Structs are packed (no padding), pointers are 16 bit.
 */
struct Type {
  enum Kind { VOID, U8, I8, U16, I16, PTR, ARRAY, STRUCT, FUNC, F16, F24 };

  Kind kind = VOID;
  Type* base = nullptr;          // PTR: pointee, ARRAY: element, FUNC: return type
  uint32_t count = 0;            // ARRAY: length
  StructDef* sdef = nullptr;     // STRUCT
  bool isConst = false;          // const-qualified (for PTR: pointee is const, e.g. const uint8_t*)
  bool selfConst = false;        // PTR only: the pointer itself is const (`T* const p`), its value cannot change
  bool isVolatile = false;       // volatile-qualified (for PTR: pointee is volatile, e.g. volatile uint8_t*): every access really happens
  std::vector<Type*> params;     // FUNC

  bool isVoid()    const { return kind == VOID; }
  bool isInt()     const { return kind == U8 || kind == I8 || kind == U16 || kind == I16; }
  bool isPtr()     const { return kind == PTR; }
  bool isArray()   const { return kind == ARRAY; }
  bool isStruct()  const { return kind == STRUCT; }
  bool isFunc()    const { return kind == FUNC; }
  bool isFloat()   const { return kind == F16 || kind == F24; }
  bool isScalar()  const { return isInt() || isPtr() || isFloat(); }
  bool isSigned()  const { return kind == I8 || kind == I16; }

  uint32_t size() const {
    switch (kind) {
      case U8: case I8: return 1;
      case U16: case I16: case PTR: case F16: return 2;
      case F24: return 3;
      case ARRAY: return count * base->size();
      case STRUCT: return sdef->size;
      default: return 0;
    }
  }

  // width of a scalar value in bytes (pointers are words)
  // (a float_24t has width 3: it lives in A:HL, nothing that moves words may touch it)
  uint32_t width() const { return size() == 1 ? 1 : size() == 3 ? 3 : 2; }
};

namespace Types {

inline std::deque<Type>& pool() { static std::deque<Type> p; return p; }
inline std::deque<StructDef>& structs() { static std::deque<StructDef> p; return p; }

inline Type* make(Type::Kind k) { pool().push_back(Type()); pool().back().kind = k; return &pool().back(); }
inline Type* prim(Type::Kind k) {
  static Type* cache[16] = {};
  if (!cache[k]) cache[k] = make(k);
  return cache[k];
}

inline Type* Void() { return prim(Type::VOID); }
inline Type* U8()   { return prim(Type::U8); }
inline Type* I8()   { return prim(Type::I8); }
inline Type* U16()  { return prim(Type::U16); }
inline Type* I16()  { return prim(Type::I16); }
inline Type* F16()  { return prim(Type::F16); }
inline Type* F24()  { return prim(Type::F24); }

inline Type* ptr(Type* to, bool constPointee = false, bool volatilePointee = false) {
  Type* t = make(Type::PTR); t->base = to; t->isConst = constPointee; t->isVolatile = volatilePointee; return t;
}
inline Type* array(Type* of, uint32_t n) {
  Type* t = make(Type::ARRAY); t->base = of; t->count = n; return t;
}
inline Type* func(Type* ret, std::vector<Type*> params) {
  Type* t = make(Type::FUNC); t->base = ret; t->params = std::move(params); return t;
}
inline Type* structType(StructDef* d) {
  Type* t = make(Type::STRUCT); t->sdef = d; return t;
}
// the unnamed (anonymous struct / union) member of `d` that holds `name`, or null
inline const Member* viaAnon(const StructDef* d, const std::string& name) {
  for (auto& m : d->members)
    if (m.anon && (m.type->sdef->find(name) || viaAnon(m.type->sdef, name))) return &m;
  return nullptr;
}
inline bool hasMember(const StructDef* d, const std::string& name) { return d->find(name) || viaAnon(d, name); }
inline StructDef* newStruct(const std::string& tag) {
  structs().push_back(StructDef()); structs().back().tag = tag; return &structs().back();
}

// the plain pooled type of an integer (qualifiers dropped)
inline Type* unqualified(Type* t) {
  switch (t->kind) { case Type::U8: return U8(); case Type::I8: return I8(); case Type::U16: return U16(); case Type::I16: return I16(); default: return t; }
}

// const-qualified copy (the pooled primitives are shared, never modify them)
inline Type* constOf(Type* t) {
  if (t->isConst) return t;
  Type* c = make(t->kind); *c = *t; c->isConst = true; return c;
}

// `T* const`: a copy of the pointer type whose own value is read only (isConst stays what the pointer points to)
inline Type* selfConstOf(Type* t) {
  if (t->selfConst) return t;
  Type* c = make(t->kind); *c = *t; c->selfConst = true; return c;
}

inline Type* volatileOf(Type* t) {
  if (t->isVolatile) return t;
  Type* c = make(t->kind); *c = *t; c->isVolatile = true; return c;
}

// is an access to an object of this type volatile (a pointer type says it of what it points to, not of itself)
inline bool isVolatileObj(const Type* t) { return t && t->isVolatile && t->kind != Type::PTR && t->kind != Type::ARRAY; }

// is the object itself read only (a pointer *to* const data is not, a `T* const` is)
inline bool readOnly(const Type* t) {
  if (t->kind == Type::PTR) return t->selfConst;
  if (t->kind == Type::ARRAY) return readOnly(t->base);
  return t->isConst;
}

inline Type* intOf(uint32_t bytes, bool isSigned) {
  if (bytes == 1) return isSigned ? I8() : U8();
  return isSigned ? I16() : U16();
}

inline bool same(const Type* a, const Type* b) {
  if (a == b) return true;
  if (!a || !b || a->kind != b->kind) return false;

  switch (a->kind) {
    case Type::PTR:    return same(a->base, b->base);
    case Type::ARRAY:  return a->count == b->count && same(a->base, b->base);
    case Type::STRUCT: return a->sdef == b->sdef;
    case Type::FUNC: {
      if (!same(a->base, b->base) || a->params.size() != b->params.size()) return false;
      for (size_t i = 0; i < a->params.size(); i++) if (!same(a->params[i], b->params[i])) return false;
      return true;
    }
    default: return true;
  }
}

inline std::string str(const Type* t) {
  if (!t) return "?";

  switch (t->kind) {
    case Type::VOID: return "void";
    case Type::U8:   return "uint8_t";
    case Type::I8:   return "int8_t";
    case Type::U16:  return "uint16_t";
    case Type::I16:  return "int16_t";
    case Type::F16:  return "float_16t";
    case Type::F24:  return "float_24t";
    case Type::PTR:  return std::string(t->isConst ? "const " : "") + std::string(t->isVolatile ? "volatile " : "") + str(t->base) + "*";
    case Type::ARRAY: return str(t->base) + "[" + (t->count ? std::to_string(t->count) : "") + "]";
    case Type::STRUCT: return std::string(t->sdef->isUnion ? "union " : "struct ") + t->sdef->tag;
    case Type::FUNC: {
      std::string s = str(t->base) + "(";
      for (size_t i = 0; i < t->params.size(); i++) s += (i ? ", " : "") + str(t->params[i]);
      return s + ")";
    }
  }

  return "?";
}

};
};
