#include "obu_chunking.h"

#include "obu_config.h"

namespace obu
{

size_t chunkCount(size_t textLength)
{
    size_t chunks = (textLength / kTextChunkSize) + 1;
    if (chunks > kMaxChunks)
    {
        chunks = kMaxChunks;
    }
    return chunks;
}

std::string chunkText(const std::string &text, size_t index)
{
    const size_t start = index * kTextChunkSize;
    if (start >= text.size())
    {
        return std::string();
    }

    return text.substr(start, kTextChunkSize);
}

} // namespace obu
