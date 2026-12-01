#include "gui_shadow.h"

#include <algorithm>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <dmsdk/dlib/log.h>
#include <dmsdk/dlib/profile.h>
#include <dmsdk/dlib/time.h>
#include <dmsdk/gamesys/resources/res_texture.h>
#include <dmsdk/graphics/graphics.h>

namespace dmDefigma
{
    // A shadow is stored at one texel per half of its sigma: a blurred shadow has no finer detail.
    static const float    TEXELS_PER_SIGMA = 2.0f;
    static const int      SUBSAMPLE_ROWS = 4;
    static const uint32_t GUTTER = 1;
    static const uint32_t MAX_ATLAS_SIZE = 2048;

    struct ShadowAtlas
    {
        dmGraphics::HTexture          m_Texture;
        dmGameSystem::TextureResource m_Resource;

        ~ShadowAtlas()
        {
            dmGraphics::DeleteTexture(dmGraphics::GetInstalledContext(), m_Texture);
        }
    };

    static ShadowStats g_Stats;

    const ShadowStats& LastShadowStats()
    {
        return g_Stats;
    }

    // --- parsing: {"width":w,"height":h,"sigma":s,"outline":[[x,y,...],...]} ---

    static const char* SkipSpace(const char* p)
    {
        while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r')
            ++p;
        return p;
    }

    static const char* FindKey(const char* json, const char* key)
    {
        size_t length = strlen(key);
        for (const char* p = strchr(json, '"'); p; p = strchr(p + 1, '"'))
        {
            if (strncmp(p + 1, key, length) == 0 && p[length + 1] == '"')
            {
                const char* colon = SkipSpace(p + length + 2);
                return *colon == ':' ? SkipSpace(colon + 1) : 0;
            }
        }
        return 0;
    }

    static bool ReadNumber(const char* json, const char* key, float* out)
    {
        const char* p = FindKey(json, key);
        if (!p)
            return false;
        char* end = 0;
        double value = strtod(p, &end);
        if (end == p || !isfinite(value))
            return false;
        *out = (float)value;
        return true;
    }

    bool ParseShadow(const char* json, ShadowDesc& out)
    {
        out.outline.clear();
        if (!ReadNumber(json, "width", &out.width) || !ReadNumber(json, "height", &out.height) || !ReadNumber(json, "sigma", &out.sigma))
            return false;
        const char* p = FindKey(json, "outline");
        if (!p || *p != '[')
            return false;
        p = SkipSpace(p + 1);
        while (*p == '[')
        {
            std::vector<float> loop;
            p = SkipSpace(p + 1);
            while (*p != ']')
            {
                char* end = 0;
                double value = strtod(p, &end);
                if (end == p || !isfinite(value))
                    return false;
                loop.push_back((float)value);
                p = SkipSpace(end);
                if (*p == ',')
                    p = SkipSpace(p + 1);
            }
            if (loop.size() >= 6 && loop.size() % 2 == 0)
                out.outline.push_back(loop);
            p = SkipSpace(p + 1);
            if (*p == ',')
                p = SkipSpace(p + 1);
        }
        return *p == ']' && out.width > 0.0f && out.height > 0.0f && out.sigma >= 0.0f;
    }

    // --- rasterisation: even-odd coverage, exact along x, SUBSAMPLE_ROWS samples along y ---

    static void Rasterise(const ShadowDesc& desc, uint32_t width, uint32_t height, float* out)
    {
        float scale_x = width / desc.width;
        float scale_y = height / desc.height;
        std::vector<float> crossings;
        for (uint32_t row = 0; row < height; ++row)
        {
            float* line = out + row * width;
            for (int sub = 0; sub < SUBSAMPLE_ROWS; ++sub)
            {
                float y = (row + (sub + 0.5f) / SUBSAMPLE_ROWS) / scale_y;
                crossings.clear();
                for (size_t l = 0; l < desc.outline.size(); ++l)
                {
                    const std::vector<float>& loop = desc.outline[l];
                    size_t count = loop.size() / 2;
                    for (size_t i = 0; i < count; ++i)
                    {
                        float x0 = loop[i * 2], y0 = loop[i * 2 + 1];
                        size_t j = (i + 1) % count;
                        float x1 = loop[j * 2], y1 = loop[j * 2 + 1];
                        if ((y0 <= y) == (y1 <= y))
                            continue;
                        crossings.push_back((x0 + (y - y0) * (x1 - x0) / (y1 - y0)) * scale_x);
                    }
                }
                std::sort(crossings.begin(), crossings.end());
                for (size_t i = 0; i + 1 < crossings.size(); i += 2)
                {
                    float a = std::max(0.0f, crossings[i]);
                    float b = std::min((float)width, crossings[i + 1]);
                    for (int cell = (int)a; cell < (int)ceilf(b); ++cell)
                    {
                        float covered = std::min(b, cell + 1.0f) - std::max(a, (float)cell);
                        line[cell] += covered / SUBSAMPLE_ROWS;
                    }
                }
            }
        }
    }

    // --- blur: three box passes per axis approximate the Gaussian ---

    static void BoxSizes(float sigma, int sizes[3])
    {
        float ideal = sqrtf(12.0f * sigma * sigma / 3.0f + 1.0f);
        int lower = (int)floorf(ideal);
        if (lower % 2 == 0)
            --lower;
        float m = (12.0f * sigma * sigma - 3 * lower * lower - 12 * lower - 9) / (-4.0f * lower - 4.0f);
        int lower_count = (int)roundf(m);
        for (int i = 0; i < 3; ++i)
            sizes[i] = i < lower_count ? lower : lower + 2;
    }

    static void BoxPass(const float* in, float* out, uint32_t count, uint32_t stride, int size)
    {
        int radius = size / 2;
        float sum = 0.0f;
        for (int i = 0; i < radius && i < (int)count; ++i)
            sum += in[i * stride];
        for (int i = 0; i < (int)count; ++i)
        {
            int add = i + radius;
            int remove = i - radius - 1;
            if (add < (int)count)
                sum += in[add * stride];
            if (remove >= 0)
                sum -= in[remove * stride];
            out[i * stride] = sum / size;
        }
    }

    static void Blur(float* image, uint32_t width, uint32_t height, float sigma)
    {
        if (sigma < 0.3f)
            return;
        int sizes[3];
        BoxSizes(sigma, sizes);
        std::vector<float> scratch(width * height);
        for (int pass = 0; pass < 3; ++pass)
        {
            for (uint32_t row = 0; row < height; ++row)
                BoxPass(image + row * width, &scratch[row * width], width, 1, sizes[pass]);
            for (uint32_t column = 0; column < width; ++column)
                BoxPass(&scratch[column], image + column, height, width, sizes[pass]);
        }
    }

    // --- packing and upload ---

    struct Entry
    {
        dmGui::HNode      node;
        ShadowSlot*       slot;
        const ShadowDesc* desc;
        uint32_t          width;
        uint32_t          height;
        uint32_t          x;
        uint32_t          y;
    };

    static void Collect(dmGui::HScene scene, dmGui::HNode parent, ShadowSlotFn slot_of, std::vector<Entry>& out)
    {
        for (dmGui::HNode node = dmGui::GetFirstChildNode(scene, parent); node != dmGui::INVALID_HANDLE; node = dmGui::GetNextNode(scene, node))
        {
            const ShadowDesc* desc = 0;
            ShadowSlot* slot = slot_of(scene, node, &desc);
            if (slot && !slot->atlas)
            {
                float texel = std::max(1.0f, desc->sigma / TEXELS_PER_SIGMA);
                Entry entry = { node, slot, desc, (uint32_t)ceilf(desc->width / texel), (uint32_t)ceilf(desc->height / texel), 0, 0 };
                out.push_back(entry);
            }
            Collect(scene, node, slot_of, out);
        }
    }

    static uint32_t NextPowerOfTwo(uint32_t value)
    {
        uint32_t result = 1;
        while (result < value)
            result <<= 1;
        return result;
    }

    static bool Pack(std::vector<Entry>& entries, uint32_t* out_width, uint32_t* out_height)
    {
        std::vector<Entry*> order;
        uint32_t area = 0;
        uint32_t widest = 0;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            order.push_back(&entries[i]);
            area += (entries[i].width + 2 * GUTTER) * (entries[i].height + 2 * GUTTER);
            widest = std::max(widest, entries[i].width + 2 * GUTTER);
        }
        std::sort(order.begin(), order.end(), [](const Entry* a, const Entry* b) { return a->height > b->height; });
        uint32_t width = NextPowerOfTwo(std::max(widest, (uint32_t)ceilf(sqrtf((float)area))));
        uint32_t x = 0, y = 0, row_height = 0;
        for (size_t i = 0; i < order.size(); ++i)
        {
            Entry* entry = order[i];
            uint32_t w = entry->width + 2 * GUTTER;
            if (x + w > width)
            {
                x = 0;
                y += row_height;
                row_height = 0;
            }
            entry->x = x + GUTTER;
            entry->y = y + GUTTER;
            x += w;
            row_height = std::max(row_height, entry->height + 2 * GUTTER);
        }
        *out_width = width;
        *out_height = NextPowerOfTwo(y + row_height);
        return width <= MAX_ATLAS_SIZE && *out_height <= MAX_ATLAS_SIZE;
    }

    static dmGraphics::HTexture Upload(const std::vector<uint8_t>& luminance, uint32_t width, uint32_t height)
    {
        dmGraphics::HContext context = dmGraphics::GetInstalledContext();
        dmGraphics::TextureCreationParams creation;
        creation.m_Width = creation.m_OriginalWidth = (uint16_t)width;
        creation.m_Height = creation.m_OriginalHeight = (uint16_t)height;
        dmGraphics::HTexture texture = dmGraphics::NewTexture(context, creation);

        dmGraphics::TextureParams params;
        params.m_Width = (uint16_t)width;
        params.m_Height = (uint16_t)height;
        params.m_MinFilter = dmGraphics::TEXTURE_FILTER_LINEAR;
        params.m_MagFilter = dmGraphics::TEXTURE_FILTER_LINEAR;
        std::vector<uint8_t> rgba;
        if (dmGraphics::IsTextureFormatSupported(context, dmGraphics::TEXTURE_FORMAT_LUMINANCE))
        {
            params.m_Format = dmGraphics::TEXTURE_FORMAT_LUMINANCE;
            params.m_Data = &luminance[0];
            params.m_DataSize = (uint32_t)luminance.size();
        }
        else
        {
            rgba.resize(luminance.size() * 4);
            for (size_t i = 0; i < luminance.size(); ++i)
                memset(&rgba[i * 4], luminance[i], 4);
            params.m_Format = dmGraphics::TEXTURE_FORMAT_RGBA;
            params.m_Data = &rgba[0];
            params.m_DataSize = (uint32_t)rgba.size();
        }
        dmGraphics::SetTexture(context, texture, params);
        return texture;
    }

    void BuildSceneShadows(dmGui::HScene scene, ShadowSlotFn slot_of)
    {
        DM_PROFILE("DefigmaShadows");
        uint64_t start = dmTime::GetMonotonicTime();
        std::vector<Entry> entries;
        Collect(scene, dmGui::INVALID_HANDLE, slot_of, entries);
        if (entries.empty())
            return;
        uint32_t width, height;
        if (!Pack(entries, &width, &height))
        {
            dmLogError("DefigmaShape: %u shadows need a texture over %u px", (uint32_t)entries.size(), MAX_ATLAS_SIZE);
            return;
        }

        std::vector<uint8_t> luminance(width * height, 0);
        std::vector<float> image;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const Entry& entry = entries[i];
            image.assign(entry.width * entry.height, 0.0f);
            Rasterise(*entry.desc, entry.width, entry.height, &image[0]);
            Blur(&image[0], entry.width, entry.height, entry.desc->sigma * entry.width / entry.desc->width);
            for (uint32_t row = 0; row < entry.height; ++row)
            {
                uint8_t* target = &luminance[(entry.y + row) * width + entry.x];
                const float* source = &image[row * entry.width];
                for (uint32_t column = 0; column < entry.width; ++column)
                    target[column] = (uint8_t)(std::min(1.0f, std::max(0.0f, source[column])) * 255.0f + 0.5f);
            }
        }
        uint64_t rasterised = dmTime::GetMonotonicTime();

        std::shared_ptr<ShadowAtlas> atlas = std::make_shared<ShadowAtlas>();
        atlas->m_Texture = Upload(luminance, width, height);
        atlas->m_Resource.m_Texture = atlas->m_Texture;
        atlas->m_Resource.m_OriginalWidth = (uint16_t)width;
        atlas->m_Resource.m_OriginalHeight = (uint16_t)height;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const Entry& entry = entries[i];
            entry.slot->atlas = atlas;
            entry.slot->uv[0] = entry.x / (float)width;
            entry.slot->uv[1] = entry.y / (float)height;
            entry.slot->uv[2] = (entry.x + entry.width) / (float)width;
            entry.slot->uv[3] = (entry.y + entry.height) / (float)height;
            ApplyShadowTexture(scene, entry.node, *entry.slot);
        }
        uint64_t uploaded = dmTime::GetMonotonicTime();

        g_Stats.shadows = (uint32_t)entries.size();
        g_Stats.width = width;
        g_Stats.height = height;
        g_Stats.raster_ms = (rasterised - start) / 1000.0;
        g_Stats.upload_ms = (uploaded - rasterised) / 1000.0;
    }

    bool IsShadowTextureCurrent(dmGui::HScene scene, dmGui::HNode node, const ShadowSlot& slot)
    {
        return dmGui::GetNodeTextureId(scene, node) == (dmhash_t)(uintptr_t)&slot.atlas->m_Resource;
    }

    void ApplyShadowTexture(dmGui::HScene scene, dmGui::HNode node, const ShadowSlot& slot)
    {
        dmGui::SetNodeTexture(scene, node, dmGui::NODE_TEXTURE_TYPE_TEXTURE, (dmGui::HTextureSource)(uintptr_t)&slot.atlas->m_Resource);
    }
}
