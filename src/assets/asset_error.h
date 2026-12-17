#pragma once

// Asset pipeline error model: a code, the file, an optional line/column and a
// short message. Importers never throw and never crash on bad input.

#include <cstdio>

#include "core/types.h"

namespace apex::assets {

enum class AssetErrorCode : u32 {
    None = 0,
    Io,
    InvalidArgument,
    InvalidFormat,
    CorruptData,
    Unsupported,
    MissingReference,
    Validation,
    OutOfMemory,
    CookFailed,
};

struct AssetError {
    AssetErrorCode code = AssetErrorCode::None;
    char file[260]{};
    u32 line = 0;
    u32 column = 0;
    char message[256]{};
};

inline void clearAssetError(AssetError *error) noexcept
{
    if (error != nullptr) {
        *error = AssetError{};
    }
}

inline void setAssetError(AssetError *error, AssetErrorCode code, const char *file,
                          const char *message, u32 line = 0, u32 column = 0) noexcept
{
    if (error == nullptr) {
        return;
    }
    error->code = code;
    error->line = line;
    error->column = column;
    std::snprintf(error->file, sizeof(error->file), "%s", file != nullptr ? file : "");
    std::snprintf(error->message, sizeof(error->message), "%s",
                  message != nullptr ? message : "");
}

inline const char *assetErrorCodeName(AssetErrorCode code) noexcept
{
    switch (code) {
    case AssetErrorCode::None:
        return "none";
    case AssetErrorCode::Io:
        return "io";
    case AssetErrorCode::InvalidArgument:
        return "invalid-argument";
    case AssetErrorCode::InvalidFormat:
        return "invalid-format";
    case AssetErrorCode::CorruptData:
        return "corrupt-data";
    case AssetErrorCode::Unsupported:
        return "unsupported";
    case AssetErrorCode::MissingReference:
        return "missing-reference";
    case AssetErrorCode::Validation:
        return "validation";
    case AssetErrorCode::OutOfMemory:
        return "out-of-memory";
    case AssetErrorCode::CookFailed:
        return "cook-failed";
    default:
        return "unknown";
    }
}

} // namespace apex::assets
