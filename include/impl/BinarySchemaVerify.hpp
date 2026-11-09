#pragma once

#include "BinarySchema.hpp"

#include <flatbuffers/flatbuffers.h>
#include <flatbuffers/reflection.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace ebe::impl {

/// @return true when `data`/`size` is a structurally valid binary schema with a root table.
///
/// Cheaper than parseBinarySchema(): it verifies the bytes without copying them.
[[nodiscard]] bool isValidBinarySchema(const std::uint8_t* data, std::size_t size);

/// Parses and structurally verifies a binary schema.
///
/// @return nullptr when `data` is null, `size` is 0, or the bytes are not a valid `reflection::Schema` with a
///         root table.
[[nodiscard]] std::shared_ptr<const BinarySchema> parseBinarySchema(const std::uint8_t* data, std::size_t size);

/// Verifies `data`/`size` against `schema`.
///
/// @return true when the payload is a structurally valid FlatBuffers buffer for the schema's root table.
[[nodiscard]] bool verifyPayload(const BinarySchema& schema, const std::uint8_t* data, std::size_t size);

/// @return true when `data`/`size` is long enough and carries `identifier` as its FlatBuffers file identifier.
[[nodiscard]] bool hasFileIdentifier(const std::uint8_t* data, std::size_t size, std::string_view identifier);

namespace detail {

// The functions below mirror flatbuffers::Verify() from flatbuffers/src/reflection.cpp (Apache-2.0). They are
// reproduced here so that payload verification stays header-only: flatbuffers::Verify() itself lives in
// libflatbuffers, and the core must not require linking it.

inline bool verifyStruct(flatbuffers::Verifier& verifier,
                         const flatbuffers::Table& parent,
                         flatbuffers::voffset_t fieldOffset,
                         const reflection::Object& object,
                         bool required) {
    const auto offset = parent.GetOptionalFieldOffset(fieldOffset);
    if (required and offset == 0) {
        return false;
    }
    return offset == 0
           or verifier.VerifyFieldStruct(reinterpret_cast<const std::uint8_t*>(&parent),
                                         offset,
                                         object.bytesize(),
                                         object.minalign());
}

inline bool verifyVectorOfStructs(flatbuffers::Verifier& verifier,
                                  const flatbuffers::Table& parent,
                                  flatbuffers::voffset_t fieldOffset,
                                  const reflection::Object& object,
                                  bool required) {
    const auto* pointer = parent.GetPointer<const std::uint8_t*>(fieldOffset);
    if (required and pointer == nullptr) {
        return false;
    }
    return pointer == nullptr or verifier.VerifyVectorOrString(pointer, object.bytesize());
}

inline bool verifyObject(flatbuffers::Verifier& verifier,
                         const reflection::Schema& schema,
                         const reflection::Object& object,
                         const flatbuffers::Table* table,
                         bool required);

inline bool verifyUnion(flatbuffers::Verifier& verifier,
                        const reflection::Schema& schema,
                        std::uint8_t unionType,
                        const std::uint8_t* element,
                        const reflection::Field& unionField) {
    if (unionType == 0) {
        return true;  // Not present.
    }
    const auto* enumDefinition = schema.enums()->Get(unionField.type()->index());
    if (enumDefinition == nullptr or unionType >= enumDefinition->values()->size()) {
        return false;
    }
    const auto* elementType = enumDefinition->values()->Get(unionType)->union_type();
    switch (elementType->base_type()) {
        case reflection::Obj: {
            const auto* elementObject = schema.objects()->Get(elementType->index());
            if (elementObject->is_struct()) {
                return verifier.VerifyFromPointer(element, elementObject->bytesize());
            }
            return verifyObject(verifier,
                                schema,
                                *elementObject,
                                reinterpret_cast<const flatbuffers::Table*>(element),
                                true);
        }
        case reflection::String:
            return verifier.VerifyString(reinterpret_cast<const flatbuffers::String*>(element));
        default:
            return false;
    }
}

inline bool verifyVector(flatbuffers::Verifier& verifier,
                         const reflection::Schema& schema,
                         const flatbuffers::Table& table,
                         const reflection::Field& vectorField) {
    FLATBUFFERS_ASSERT(vectorField.type()->base_type() == reflection::Vector);
    if (not table.VerifyField<flatbuffers::uoffset_t>(verifier,
                                                      vectorField.offset(),
                                                      sizeof(flatbuffers::uoffset_t))) {
        return false;
    }

    switch (vectorField.type()->element()) {
        case reflection::UType:
            return verifier.VerifyVector(flatbuffers::GetFieldV<std::uint8_t>(table, vectorField));
        case reflection::Bool:
        case reflection::Byte:
        case reflection::UByte:
            return verifier.VerifyVector(flatbuffers::GetFieldV<std::int8_t>(table, vectorField));
        case reflection::Short:
        case reflection::UShort:
            return verifier.VerifyVector(flatbuffers::GetFieldV<std::int16_t>(table, vectorField));
        case reflection::Int:
        case reflection::UInt:
            return verifier.VerifyVector(flatbuffers::GetFieldV<std::int32_t>(table, vectorField));
        case reflection::Long:
        case reflection::ULong:
            return verifier.VerifyVector(flatbuffers::GetFieldV<std::int64_t>(table, vectorField));
        case reflection::Float:
            return verifier.VerifyVector(flatbuffers::GetFieldV<float>(table, vectorField));
        case reflection::Double:
            return verifier.VerifyVector(flatbuffers::GetFieldV<double>(table, vectorField));
        case reflection::String: {
            const auto* strings =
                flatbuffers::GetFieldV<flatbuffers::Offset<flatbuffers::String>>(table, vectorField);
            return verifier.VerifyVector(strings) and verifier.VerifyVectorOfStrings(strings);
        }
        case reflection::Obj: {
            const auto* object = schema.objects()->Get(vectorField.type()->index());
            if (object->is_struct()) {
                return verifyVectorOfStructs(verifier, table, vectorField.offset(), *object, vectorField.required());
            }
            const auto* tables =
                flatbuffers::GetFieldV<flatbuffers::Offset<flatbuffers::Table>>(table, vectorField);
            if (not verifier.VerifyVector(tables)) {
                return false;
            }
            if (tables == nullptr) {
                return true;
            }
            for (flatbuffers::uoffset_t i = 0; i < tables->size(); ++i) {
                if (not verifyObject(verifier, schema, *object, tables->Get(i), true)) {
                    return false;
                }
            }
            return true;
        }
        case reflection::Union: {
            const auto* elements =
                flatbuffers::GetFieldV<flatbuffers::Offset<std::uint8_t>>(table, vectorField);
            if (not verifier.VerifyVector(elements)) {
                return false;
            }
            if (elements == nullptr) {
                return true;
            }
            // The union type vector is the field that precedes the value vector.
            const auto typeOffset =
                static_cast<flatbuffers::voffset_t>(vectorField.offset() - sizeof(flatbuffers::voffset_t));
            const auto* types = table.GetPointer<flatbuffers::Vector<std::uint8_t>*>(typeOffset);
            if (not verifier.VerifyVector(types)) {
                return false;
            }
            if (types == nullptr or types->size() != elements->size()) {
                return false;
            }
            for (flatbuffers::uoffset_t i = 0; i < elements->size(); ++i) {
                if (not verifyUnion(verifier, schema, types->Get(i), elements->Get(i), vectorField)) {
                    return false;
                }
            }
            return true;
        }
        case reflection::Vector:
        case reflection::None:
        default:
            FLATBUFFERS_ASSERT(false);
            return false;
    }
}

inline bool verifyObject(flatbuffers::Verifier& verifier,
                         const reflection::Schema& schema,
                         const reflection::Object& object,
                         const flatbuffers::Table* table,
                         bool required) {
    if (table == nullptr) {
        return not required;
    }
    if (not table->VerifyTableStart(verifier)) {
        return false;
    }

    for (flatbuffers::uoffset_t i = 0; i < object.fields()->size(); ++i) {
        const auto* field = object.fields()->Get(i);
        switch (field->type()->base_type()) {
            case reflection::None:
                FLATBUFFERS_ASSERT(false);
                break;
            case reflection::UType:
                if (not table->VerifyField<std::uint8_t>(verifier, field->offset(), sizeof(std::uint8_t))) {
                    return false;
                }
                break;
            case reflection::Bool:
            case reflection::Byte:
            case reflection::UByte:
                if (not table->VerifyField<std::int8_t>(verifier, field->offset(), sizeof(std::int8_t))) {
                    return false;
                }
                break;
            case reflection::Short:
            case reflection::UShort:
                if (not table->VerifyField<std::int16_t>(verifier, field->offset(), sizeof(std::int16_t))) {
                    return false;
                }
                break;
            case reflection::Int:
            case reflection::UInt:
                if (not table->VerifyField<std::int32_t>(verifier, field->offset(), sizeof(std::int32_t))) {
                    return false;
                }
                break;
            case reflection::Long:
            case reflection::ULong:
                if (not table->VerifyField<std::int64_t>(verifier, field->offset(), sizeof(std::int64_t))) {
                    return false;
                }
                break;
            case reflection::Float:
                if (not table->VerifyField<float>(verifier, field->offset(), sizeof(float))) {
                    return false;
                }
                break;
            case reflection::Double:
                if (not table->VerifyField<double>(verifier, field->offset(), sizeof(double))) {
                    return false;
                }
                break;
            case reflection::String:
                if (not table->VerifyField<flatbuffers::uoffset_t>(verifier,
                                                                   field->offset(),
                                                                   sizeof(flatbuffers::uoffset_t))
                    or not verifier.VerifyString(flatbuffers::GetFieldS(*table, *field))) {
                    return false;
                }
                break;
            case reflection::Vector:
                if (not verifyVector(verifier, schema, *table, *field)) {
                    return false;
                }
                break;
            case reflection::Obj: {
                const auto* childObject = schema.objects()->Get(field->type()->index());
                if (childObject->is_struct()) {
                    if (not verifyStruct(verifier, *table, field->offset(), *childObject, field->required())) {
                        return false;
                    }
                } else if (not verifyObject(verifier,
                                            schema,
                                            *childObject,
                                            flatbuffers::GetFieldT(*table, *field),
                                            field->required())) {
                    return false;
                }
                break;
            }
            case reflection::Union: {
                // The union type is the field that precedes the value field.
                const auto unionTypeOffset =
                    static_cast<flatbuffers::voffset_t>(field->offset() - sizeof(flatbuffers::voffset_t));
                const auto unionType = table->GetField<std::uint8_t>(unionTypeOffset, 0);
                const auto* unionValue =
                    reinterpret_cast<const std::uint8_t*>(flatbuffers::GetFieldT(*table, *field));
                if (not verifyUnion(verifier, schema, unionType, unionValue, *field)) {
                    return false;
                }
                break;
            }
            default:
                FLATBUFFERS_ASSERT(false);
                break;
        }
    }

    return verifier.EndTable();
}

inline bool verifyBuffer(const reflection::Schema& schema,
                         const reflection::Object& root,
                         const std::uint8_t* data,
                         std::size_t size) {
    flatbuffers::Verifier verifier(data, size);
    return verifyObject(verifier, schema, root, flatbuffers::GetAnyRoot(data), /*required=*/true);
}

}  // namespace detail

inline bool isValidBinarySchema(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr or size == 0) {
        return false;
    }

    flatbuffers::Verifier verifier(data, size);
    if (not verifier.VerifyBuffer<reflection::Schema>(reflection::SchemaIdentifier())) {
        return false;
    }

    const auto* root = flatbuffers::GetRoot<reflection::Schema>(data);
    return root != nullptr and root->root_table() != nullptr;
}

inline std::shared_ptr<const BinarySchema> parseBinarySchema(const std::uint8_t* data, std::size_t size) {
    if (not isValidBinarySchema(data, size)) {
        return nullptr;
    }

    auto schema = std::make_shared<BinarySchema>();
    schema->bytes.assign(data, data + size);

    // Parse the copy, not the caller's bytes: the reflection pointers must stay valid for as long as the
    // BinarySchema lives, and the caller keeps ownership of `data`.
    schema->root      = flatbuffers::GetRoot<reflection::Schema>(schema->bytes.data());
    schema->rootTable = schema->root->root_table();
    return schema;
}

inline bool verifyPayload(const BinarySchema& schema, const std::uint8_t* data, std::size_t size) {
    if (schema.root == nullptr or schema.rootTable == nullptr or data == nullptr or size == 0) {
        return false;
    }
    return detail::verifyBuffer(*schema.root, *schema.rootTable, data, size);
}

inline bool hasFileIdentifier(const std::uint8_t* data, std::size_t size, std::string_view identifier) {
    if (data == nullptr or identifier.size() != flatbuffers::kFileIdentifierLength) {
        return false;
    }

    // The identifier sits after the root offset, so the buffer must be at least that long.
    constexpr std::size_t IDENTIFIER_END = sizeof(flatbuffers::uoffset_t) + flatbuffers::kFileIdentifierLength;
    if (size < IDENTIFIER_END) {
        return false;
    }

    const std::string expected{identifier};
    return flatbuffers::BufferHasIdentifier(data, expected.c_str());
}

}  // namespace ebe::impl
