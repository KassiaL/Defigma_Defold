#pragma once

#include <stdint.h>
#include <memory>
#include <vector>

#include <dmsdk/gui/gui.h>

namespace dmDefigma
{
    // The drop shadow of an image: an outline of the caster in the pixels of the shadow box (Figma
    // axes), the size of that box and the Gaussian sigma of the blur, in the same pixels.
    struct ShadowDesc
    {
        float                            width;
        float                            height;
        float                            sigma;
        std::vector<std::vector<float> > outline;
    };

    // One texture holding the blurred shadows of every shadow node a scene had when it was built.
    struct ShadowAtlas;

    struct ShadowSlot
    {
        std::shared_ptr<ShadowAtlas> atlas;
        float                        uv[4];
    };

    struct ShadowStats
    {
        uint32_t shadows;
        uint32_t width;
        uint32_t height;
        double   raster_ms;
        double   upload_ms;
    };

    bool ParseShadow(const char* json, ShadowDesc& out);

    typedef ShadowSlot* (*ShadowSlotFn)(dmGui::HScene scene, dmGui::HNode node, const ShadowDesc** desc);

    // Rasterises the outline of every shadow node in the scene that has no slot yet (slot_of answers
    // null for other nodes), blurs it, packs all of them into one texture and points the nodes at it.
    void BuildSceneShadows(dmGui::HScene scene, ShadowSlotFn slot_of);

    bool IsShadowTextureCurrent(dmGui::HScene scene, dmGui::HNode node, const ShadowSlot& slot);
    void ApplyShadowTexture(dmGui::HScene scene, dmGui::HNode node, const ShadowSlot& slot);

    const ShadowStats& LastShadowStats();
}
