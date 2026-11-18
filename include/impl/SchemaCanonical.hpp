#pragma once

#include <flatbuffers/flatbuffers.h>
#include <flatbuffers/reflection.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace ebe::impl {

/// Canonical representation of a binary FlatBuffers schema (`.bfbs`).
///
/// Two schemas are considered equal when their canonical byte streams are equal. The canonical form
/// deliberately ignores information that does not affect the wire format or the schema semantics:
/// `declaration_file`, `fbs_files` and documentation. Everything else (objects, fields, enums, services,
/// attributes, defaults, offsets and type references) is serialised in a deterministic order, so the
/// result does not depend on the order in which the schema was declared or on the paths used to build it.
namespace schema_canonical {

namespace detail {

inline void appendU8(std::vector<std::uint8_t>& out, std::uint8_t value) {
    out.push_back(value);
}

inline void appendU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xFFu));
}

inline void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32u; shift += 8u) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
}

inline void appendU64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (unsigned shift = 0; shift < 64u; shift += 8u) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
}

inline void appendI64(std::vector<std::uint8_t>& out, std::int64_t value) {
    appendU64(out, static_cast<std::uint64_t>(value));
}

inline void appendF64(std::vector<std::uint8_t>& out, double value) {
    appendU64(out, std::bit_cast<std::uint64_t>(value));
}

inline void appendString(std::vector<std::uint8_t>& out, std::string_view value) {
    appendU32(out, static_cast<std::uint32_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
}

inline std::string_view view(const flatbuffers::String* value) {
    return value == nullptr ? std::string_view{} : value->string_view();
}

/// Appends attributes as a sorted sequence of (key, value) pairs.
inline void appendAttributes(
    std::vector<std::uint8_t>& out,
    const flatbuffers::Vector<flatbuffers::Offset<reflection::KeyValue>>* attributes) {
    std::vector<std::pair<std::string_view, std::string_view>> pairs;
    if (attributes != nullptr) {
        pairs.reserve(attributes->size());
        for (const auto* attribute : *attributes) {
            pairs.emplace_back(view(attribute->key()), view(attribute->value()));
        }
    }
    std::sort(pairs.begin(), pairs.end());

    appendU32(out, static_cast<std::uint32_t>(pairs.size()));
    for (const auto& [key, value] : pairs) {
        appendString(out, key);
        appendString(out, value);
    }
}

/// Resolves the name a type refers to, so the canonical form does not depend on declaration order.
inline std::string_view typeReferenceName(const reflection::Type* type, const reflection::Schema* schema) {
    if (type == nullptr or type->index() < 0) {
        return {};
    }

    const auto index = static_cast<flatbuffers::uoffset_t>(type->index());
    const auto base  = type->base_type();
    const bool objectReference =
        base == reflection::BaseType::Obj
        or ((base == reflection::BaseType::Vector or base == reflection::BaseType::Vector64
             or base == reflection::BaseType::Array)
            and type->element() == reflection::BaseType::Obj);

    if (objectReference) {
        const auto* objects = schema->objects();
        if (objects != nullptr and index < objects->size()) {
            return view(objects->Get(index)->name());
        }
        return {};
    }

    const auto* enums = schema->enums();
    if (enums != nullptr and index < enums->size()) {
        return view(enums->Get(index)->name());
    }
    return {};
}

inline void appendType(std::vector<std::uint8_t>& out,
                       const reflection::Type*  type,
                       const reflection::Schema* schema) {
    if (type == nullptr) {
        appendU8(out, 0xFFu);
        return;
    }

    appendU8(out, static_cast<std::uint8_t>(type->base_type()));
    appendU8(out, static_cast<std::uint8_t>(type->element()));
    appendU16(out, type->fixed_length());
    appendU32(out, type->base_size());
    appendU32(out, type->element_size());
    appendString(out, typeReferenceName(type, schema));
}

template <typename T>
std::vector<const T*> sortedByName(const flatbuffers::Vector<flatbuffers::Offset<T>>* values) {
    std::vector<const T*> sorted;
    if (values != nullptr) {
        sorted.reserve(values->size());
        for (const auto* value : *values) {
            sorted.push_back(value);
        }
    }
    std::sort(sorted.begin(), sorted.end(), [](const T* lhs, const T* rhs) {
        return view(lhs->name()) < view(rhs->name());
    });
    return sorted;
}

inline void appendObject(std::vector<std::uint8_t>& out,
                         const reflection::Object* object,
                         const reflection::Schema* schema) {
    appendString(out, view(object->name()));
    appendU8(out, object->is_struct() ? 1u : 0u);
    appendU32(out, static_cast<std::uint32_t>(object->minalign()));
    appendU32(out, static_cast<std::uint32_t>(object->bytesize()));
    appendAttributes(out, object->attributes());

    const auto fields = sortedByName(object->fields());
    appendU32(out, static_cast<std::uint32_t>(fields.size()));
    for (const auto* field : fields) {
        appendString(out, view(field->name()));
        appendU16(out, field->id());
        appendU16(out, field->offset());
        appendI64(out, field->default_integer());
        appendF64(out, field->default_real());
        appendU8(out, field->deprecated() ? 1u : 0u);
        appendU8(out, field->required() ? 1u : 0u);
        appendU8(out, field->key() ? 1u : 0u);
        appendU8(out, field->optional() ? 1u : 0u);
        appendU8(out, field->offset64() ? 1u : 0u);
        appendU16(out, field->padding());
        appendAttributes(out, field->attributes());
        appendType(out, field->type(), schema);
    }
}

inline void appendEnum(std::vector<std::uint8_t>& out,
                       const reflection::Enum*   enumeration,
                       const reflection::Schema* schema) {
    appendString(out, view(enumeration->name()));
    appendU8(out, enumeration->is_union() ? 1u : 0u);
    appendAttributes(out, enumeration->attributes());
    appendType(out, enumeration->underlying_type(), schema);

    const auto values = sortedByName(enumeration->values());
    appendU32(out, static_cast<std::uint32_t>(values.size()));
    for (const auto* value : values) {
        appendString(out, view(value->name()));
        appendI64(out, value->value());
        appendAttributes(out, value->attributes());
        appendType(out, value->union_type(), schema);
    }
}

inline void appendService(std::vector<std::uint8_t>& out, const reflection::Service* service) {
    appendString(out, view(service->name()));
    appendAttributes(out, service->attributes());

    const auto calls = sortedByName(service->calls());
    appendU32(out, static_cast<std::uint32_t>(calls.size()));
    for (const auto* call : calls) {
        appendString(out, view(call->name()));
        appendString(out, call->request() == nullptr ? std::string_view{} : view(call->request()->name()));
        appendString(out, call->response() == nullptr ? std::string_view{} : view(call->response()->name()));
        appendAttributes(out, call->attributes());
    }
}

}  // namespace detail

/// @return true when `binarySchema` is a structurally valid `.bfbs` buffer.
[[nodiscard]] inline bool verify(std::span<const std::uint8_t> binarySchema) {
    if (binarySchema.empty()) {
        return false;
    }
    flatbuffers::Verifier verifier(binarySchema.data(), binarySchema.size());
    return reflection::VerifySchemaBuffer(verifier);
}

/// Serialises the schema into a deterministic byte stream.
///
/// The caller must pass a buffer that already passed verify().
[[nodiscard]] inline std::vector<std::uint8_t> canonicalize(std::span<const std::uint8_t> binarySchema) {
    std::vector<std::uint8_t> out;
    if (binarySchema.empty()) {
        return out;
    }

    const auto* schema = reflection::GetSchema(binarySchema.data());
    if (schema == nullptr) {
        return out;
    }

    detail::appendString(out, detail::view(schema->file_ident()));
    detail::appendString(out, detail::view(schema->file_ext()));
    detail::appendU64(out, static_cast<std::uint64_t>(schema->advanced_features()));
    detail::appendString(out,
                         schema->root_table() == nullptr ? std::string_view{}
                                                         : detail::view(schema->root_table()->name()));

    const auto objects = detail::sortedByName(schema->objects());
    detail::appendU32(out, static_cast<std::uint32_t>(objects.size()));
    for (const auto* object : objects) {
        detail::appendObject(out, object, schema);
    }

    const auto enums = detail::sortedByName(schema->enums());
    detail::appendU32(out, static_cast<std::uint32_t>(enums.size()));
    for (const auto* enumeration : enums) {
        detail::appendEnum(out, enumeration, schema);
    }

    const auto services = detail::sortedByName(schema->services());
    detail::appendU32(out, static_cast<std::uint32_t>(services.size()));
    for (const auto* service : services) {
        detail::appendService(out, service);
    }

    return out;
}

/// FNV-1a 64-bit over the canonical byte stream.
[[nodiscard]] inline std::uint64_t fingerprint(std::span<const std::uint8_t> canonical) noexcept {
    std::uint64_t hash = 0xcbf29ce484222645ULL;
    for (const auto byte : canonical) {
        hash ^= byte;
        hash *= 0x00000100000001b3ULL;
    }
    return hash;
}

/// @return true when both buffers describe the same schema.
[[nodiscard]] inline bool equal(std::span<const std::uint8_t> lhs, std::span<const std::uint8_t> rhs) {
    if (lhs.empty() or rhs.empty()) {
        return false;
    }
    return canonicalize(lhs) == canonicalize(rhs);
}

}  // namespace schema_canonical

}  // namespace ebe::impl
