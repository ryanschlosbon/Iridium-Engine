#pragma once

#include "assets/texture/TextureMipGenerator.h"
#include "assets/texture/TextureProduct.h"

#include <vector>

namespace Iridium {

    // M7.9.2f (C2): specular anti-aliasing from normal-map variance.
    //
    // A mip of a normal map stores the normalized average of the normals
    // beneath it. The spread of those normals is lost, so a distant bumpy
    // surface shades as smooth and its highlight sparkles under motion. This
    // pass puts the spread back into the roughness the surface is shaded
    // with: each roughness mip below the base adds the variance of the
    // normals under its texel to GGX alpha squared,
    //
    //   alpha'^2 = min(1, alpha^2 + strength * 2 / kappa),
    //   kappa = (3r - r^3) / (1 - r^2)
    //
    // where r is the length of the average unit normal (a von Mises-Fisher
    // fit of the normal distribution; 2/kappa is its slope variance, which a
    // Beckmann-like lobe adds to alpha squared). alpha = perceptual^2, as in
    // material_bsdf.glsl.
    //
    // The normals are the glTF normal map's: XY from the image with Z
    // reconstructed (as the runtime does), normalized, then XY scaled by the
    // material's normal scale and normalized again. Each roughness level
    // takes the area average of those normals over its texels' UV extent,
    // so the roughness and normal maps may differ in size. The added variance
    // is then averaged over each texel and its neighbours (a 1-2-1 tent, the
    // span of a bilinear footprint), so sparse detail such as paint specks
    // widens the highlight evenly instead of mottling it. The base level is
    // left as authored (times the baked factor): where the base is sampled
    // the normal map shows its own detail.
    //
    // `mips` is the roughness chain (green = perceptual roughness before the
    // factor); every level's green is multiplied by the factor, which the
    // material then drops. `normalSource` is the decoded normal image
    // (level 0, values in 0..1).
    void applyRoughnessVariance(std::vector<FloatRgbaImage>& mips,
        const FloatRgbaImage& normalSource,
        const TextureRoughnessVarianceSettings& settings);

    // The chain of a generated roughness view before the variance: the
    // sizes of a full chain over `width` x `height`, every texel one (so
    // metallic keeps the material's factor and roughness becomes the
    // roughness factor once baked).
    [[nodiscard]] std::vector<FloatRgbaImage> constantRoughnessChain(
        uint32_t width, uint32_t height);

} // namespace Iridium
