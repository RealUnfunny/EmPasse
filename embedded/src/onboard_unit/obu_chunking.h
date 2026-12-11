#pragma once

#include <cstddef>
#include <string>

namespace obu
{

size_t chunkCount(size_t textLength);

// Returns the text carried by chunk `index` (which is zero padded
// by the caller).
std::string chunkText(const std::string &text, size_t index);

} // namespace obu
