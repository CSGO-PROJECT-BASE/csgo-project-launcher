import * as THREE from 'three';

import type { ItemPreviewGlove, ItemPreviewMaterial } from '../../bridge/types';

/**
 * Gloves: a port of CS:GO's CustomCharacter compositing shader
 * (materialsystem/stdshaders/custom_character_fxc.h, customcharacter.cpp)
 * for the 3D item preview.
 *
 * A glove finish is not a pattern over a weapon; it is a whole material
 * description. The kit's VMT names up to eight palette colours, laid down
 * through a material mask (rgb picks between four material types, alpha
 * indexes the palette), four slices of detail / detail-normal / grunge
 * volumes, and a long list of per-material-type vectors that drive
 * curvature wear, damage, grime and bleaching. The game runs that once for
 * the base colour, once for the normal map and once for masks1, then draws
 * the hand with its "character" shader. This module does the same three
 * passes (plus one that folds the results into the viewer's PBR surface
 * sheet), with the arithmetic copied line for line.
 *
 * Volume sheets arrive as one tall image, slice k at rows k*h .. (k+1)*h,
 * top mip only; the game samples them at z = 0, 0.375, 0.625 and 1, which
 * with four slices lands exactly on slice 0, 1, 2 and 3.
 */

export const GLOVE_FRAGMENT = /* glsl */ `
precision highp float;
precision highp int;
varying vec2 vUv;

uniform int uMode;                 // 0 base, 1 normal, 2 masks1, 3 surface, 4 albedo
uniform sampler2D uBump;      uniform bool uHasBump;
uniform sampler2D uMasks1;    uniform bool uHasMasks1;
uniform sampler2D uMaterialMask;
uniform sampler2D uAo;        uniform bool uHasAo;
uniform sampler2D uGrunge;    uniform bool uHasGrunge;   uniform float uGrungeSlices;
uniform sampler2D uDetail;    uniform bool uHasDetail;   uniform float uDetailSlices;
uniform sampler2D uDetailNormal; uniform bool uHasDetailNormal; uniform float uDetailNormalSlices;
uniform sampler2D uPattern;   uniform int uUsePattern;   // 0 none, 1 palette, 2 custom paint, 3/4 all-over
uniform sampler2D uNoise;     uniform bool uHasNoise;
uniform bool uBaseAlphaPhongMask, uBaseAlphaEnvMask, uBumpAlphaEnvMask;

uniform vec4 uDetailScale;
uniform vec4 uDetailSpecBoost, uDamageDetailSpecBoost;
uniform vec4 uDetailEnvBoost, uDamageDetailEnvBoost;
uniform vec4 uDetailPhongAlbedoTint, uDetailWarpIndex, uDetailMetalness;
uniform vec4 uDetailNormalDepth, uDamageNormalEdgeDepth;
uniform vec4 uDamageLevels01, uDamageLevels23;
uniform vec4 uPatternXf0, uPatternXf1;
uniform ivec4 uPatternColorIndices;
uniform float uWearProgress, uPatternDetailInfluence, uTexelSize;
uniform int uPatternReplaceIndex;
uniform vec3 uPalette[8];
uniform vec4 uGrungeXf0, uGrungeXf1;
uniform vec4 uWearBleaching, uWearDetailPhongBoost, uWearDetailEnvBoost;
uniform vec4 uDamageEdgePhongBoost, uDamageEdgeEnvBoost;
uniform vec4 uCurvatureWearBoost, uCurvatureWearPower;
uniform vec4 uDamageDetailSaturation, uDamageBleaching, uDetailGrungeFactor;
uniform float uPatternPhongFactor, uPatternPaintThickness, uFlipFixup;
uniform vec4 uDamageBrightness, uGrungeMax, uGrimeSaturation, uGrimeBrightness;
uniform vec4 uGrungeRot0, uGrungeRot1, uPatternRot0, uPatternRot1;

// surface pass inputs (mode 3)
uniform sampler2D uBaseRT, uNormalRT, uMasksRT;
uniform float uPhongBoost, uPhongAlbedoBoost;
uniform bool uHasEnvmap; uniform float uEnvmapStrength;

const vec3 g_lum = vec3(0.299, 0.587, 0.114);
const vec3 g_unitVec = vec3(0.577, 0.577, 0.577);

// The sRGB curve itself (12 Oct 2026), not pow(c, 2.2). The game reads its
// sRGB sheets through the graphics card's sRGB decode and turns the kit
// colours into linear with the same curve on the CPU (in stdshader_dx9:
// 0.04045, /12.92, ^2.4), and three.js writes the screen
// back out with it. pow 2.2 sits well under that curve in the darks -- a
// 17/255 black came out at half its brightness on screen.
vec3 toLinear(vec3 c) {
  c = max(c, vec3(0.0));
  return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

// material_specwarp.vtf, band by band: (phong exponent, gain) fitted to each
// 4-row band of the lookup (rows 0-39; nothing is drawn below them).
vec2 warpBand(int band) {
  if (band == 0) return vec2(17.0, 0.99);
  if (band == 1) return vec2(1.0, 1.0);     // a lambert-wide sheen: cloth
  if (band == 2) return vec2(18.0, 0.91);
  if (band == 3) return vec2(108.0, 1.0);   // patent / metal
  if (band == 4) return vec2(22.0, 0.99);
  if (band == 5) return vec2(9.0, 0.85);
  if (band == 6) return vec2(22.0, 1.0);
  if (band == 7) return vec2(44.0, 1.0);
  if (band == 8) return vec2(15.0, 0.96);
  return vec2(38.0, 0.93);
}
float phongRoughness(float e) { return clamp(sqrt(2.0 / (e + 2.0)), 0.08, 1.0); }

// HLSL smoothstep (defined for reversed edges too).
float sstep(float e0, float e1, float x) {
  float t = clamp((x - e0) / (e1 - e0), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

// tex3D on a stacked volume: the slice the game's z lands on, uv repeating
// inside the slice.
vec4 tex3(sampler2D atlas, vec2 uv, int slice, float slices) {
  vec2 inSlice = fract(uv);
  // keep inside the slice's rows (half a texel in), so linear filtering never
  // bleeds into the neighbouring slice
  inSlice.y = clamp(inSlice.y, 0.002, 0.998);
  return texture2D(atlas, vec2(inSlice.x, (inSlice.y + float(slice)) / slices));
}

vec3 colorize(vec3 cVal, vec3 cColor, float fBrightness, float fSaturation) {
  if (fSaturation > 0.0) {
    float fLocalSaturation = fSaturation;
    vec3 cRetVal = normalize(cColor * dot(cColor, g_lum));
    fLocalSaturation *= pow(abs(dot(cRetVal - g_unitVec, g_unitVec)), 0.2);
    fLocalSaturation = clamp(fLocalSaturation, 0.0, 1.0);
    vec3 cDiff = normalize(cRetVal - g_unitVec);
    cRetVal = clamp(cDiff * 2.0 + 1.0, 0.0, 1.0);
    vec3 temp = cRetVal * g_lum;
    float fSaturatedBrightness = fBrightness / (temp.r + temp.g + temp.b);
    cRetVal = mix(cVal, cRetVal * fSaturatedBrightness, fLocalSaturation);
    return cRetVal;
  }
  return mix(cVal, vec3(dot(cVal, g_lum)), -fSaturation);
}

float fourWayLerp(vec4 v, vec3 m) {
  float f = mix(v.x, v.y, m.r);
  f = mix(f, v.z, m.g);
  f = mix(f, v.w, m.b);
  return f;
}
vec2 fourWayLerp2(vec2 v0, vec2 v1, vec2 v2, vec2 v3, vec3 m) {
  vec2 f = mix(v0, v1, m.r);
  f = mix(f, v2, m.g);
  f = mix(f, v3, m.b);
  return f;
}
vec4 fourWayLerp4(vec4 v0, vec4 v1, vec4 v2, vec4 v3, vec3 m) {
  vec4 f = mix(v0, v1, m.r);
  f = mix(f, v2, m.g);
  f = mix(f, v3, m.b);
  return f;
}

vec2 xf(vec4 r0, vec4 r1, vec2 uv) {
  return vec2(dot(uv, r0.xy) + r0.w, dot(uv, r1.xy) + r1.w);
}

vec4 sampleGrunge(vec2 uv, int k) {
  if (!uHasGrunge) return vec4(0.5, 0.5, 0.5, 0.5);
  vec4 g = tex3(uGrunge, uv, k, uGrungeSlices);
  g.rgb = toLinear(g.rgb);   // bound sRGB
  return g;
}

void main() {
  vec2 vTexcoord = vUv;

  if (uMode == 3) {
    // The viewer's surface sheet from the three composites, the way the
    // character shader reads them: spec mask from base or bump alpha,
    // masks1 g = phong albedo tint, b = diffuse multiplier, a = warp index.
    vec4 base = texture2D(uBaseRT, vTexcoord);
    vec4 nrm = texture2D(uNormalRT, vTexcoord);
    vec4 m1 = texture2D(uMasksRT, vTexcoord);
    float specMask = uBaseAlphaPhongMask ? base.a : nrm.a;
    float envMask = uBaseAlphaEnvMask ? base.a : (uBumpAlphaEnvMask ? nrm.a : 1.0);
    float tint = m1.g;
    float maxc = max(base.r, max(base.g, base.b));
    float tinted = 1.0 - exp(-specMask * uPhongAlbedoBoost * maxc);
    float metal = tint * tinted;
    // The warp index is the row of material_specwarp.vtf the game looks the
    // highlight up in (tex2D(warp, (N.H, index))): a bank of 4-row bands,
    // each a lobe. Each band fitted as gain * pow(N.H, e); the sampler's
    // bilinear blend between rows is kept.
    float warpRow = clamp(m1.a * 256.0 - 0.5, 0.0, 39.0);
    int r0 = int(floor(warpRow));
    int r1 = min(r0 + 1, 39);
    vec2 band0 = warpBand(r0 / 4);
    vec2 band1 = warpBand(r1 / 4);
    float t = fract(warpRow);
    float rough = mix(phongRoughness(band0.x), phongRoughness(band1.x), t);
    float gain = mix(band0.y, band1.y, t);
    // a hand without $envmap reflects nothing in the game; with one, the
    // env mask times the tint's brightness says how much
    float env = uHasEnvmap ? envMask * uEnvmapStrength : 0.0;
    float specular = clamp(0.1 + specMask * uPhongBoost * gain * 2.0 + env, 0.1, 1.0);
    gl_FragColor = vec4(1.0, rough, metal, specular);
    return;
  }
  if (uMode == 4) {
    // The diffuse the character shader ends up with: the base times masks1 b
    // ("metalness", a plain multiplier there) -- applied after the base has
    // served as the highlight's tint, so it is not folded into pass 0.
    vec4 base = texture2D(uBaseRT, vTexcoord);
    vec4 m1 = texture2D(uMasksRT, vTexcoord);
    gl_FragColor = vec4(base.rgb * m1.b, 1.0);
    return;
  }

  vec4 vBaseTextureSample = vec4(1.0);
  vec4 vNormalSample = uHasBump ? texture2D(uBump, vTexcoord) : vec4(0.5, 0.5, 1.0, 1.0);
  vec4 vMasks1Params = uHasMasks1 ? texture2D(uMasks1, vTexcoord) : vec4(1.0, 0.0, 1.0, 0.0);

  vec4 vMaterialMaskSample = texture2D(uMaterialMask, vTexcoord);

  if (uMode == 2) {
    // GENERATEMASKS1: cheap, no filtering
    float fPhongAlbedoTint = fourWayLerp(uDetailPhongAlbedoTint, vMaterialMaskSample.rgb);
    float fWarpIndex = fourWayLerp(uDetailWarpIndex, vMaterialMaskSample.rgb);
    float fMetalness = fourWayLerp(uDetailMetalness, vMaterialMaskSample.rgb);
    vMasks1Params.gba = vec3(fPhongAlbedoTint, fMetalness, fWarpIndex);
    gl_FragColor = vMasks1Params;
    return;
  }

  bool genBase = uMode == 0;
  bool genNormal = uMode == 1;

  vec4 fvSampleOffset[9];
  fvSampleOffset[0] = vec4(0.0, 0.0, 0.319727891, 0.0);
  fvSampleOffset[1] = vec4(-1.0, -1.0, 0.051020408, 0.075);
  fvSampleOffset[2] = vec4(-1.0, 0.0, 0.119047619, 0.175);
  fvSampleOffset[3] = vec4(-1.0, 1.0, 0.051020408, 0.075);
  fvSampleOffset[4] = vec4(0.0, -1.0, 0.119047619, 0.175);
  fvSampleOffset[5] = vec4(0.0, 1.0, 0.119047619, 0.175);
  fvSampleOffset[6] = vec4(1.0, -1.0, 0.051020408, 0.075);
  fvSampleOffset[7] = vec4(1.0, 0.0, 0.119047619, 0.175);
  fvSampleOffset[8] = vec4(1.0, 1.0, 0.051020408, 0.075);

  vec4 vAOSample = uHasAo ? texture2D(uAo, vTexcoord) : vec4(1.0, 1.0, 0.0, 1.0);
  float fAO = vAOSample.g;
  float fWear = vAOSample.b;
  float fCurvatureWearPower = fourWayLerp(uCurvatureWearPower, vMaterialMaskSample.rgb);
  float fCurvature = pow(vAOSample.r, fCurvatureWearPower);
  float fDurability = vAOSample.a;

  // Grunge
  vec2 fvGrungeTexcoord = xf(uGrungeXf0, uGrungeXf1, vTexcoord);
  vec4 cGrunge = fourWayLerp4(sampleGrunge(fvGrungeTexcoord, 0), sampleGrunge(fvGrungeTexcoord, 1),
                              sampleGrunge(fvGrungeTexcoord, 2), sampleGrunge(fvGrungeTexcoord, 3), vMaterialMaskSample.rgb);

  // Damage
  vec2 fvDamageLevels = fourWayLerp2(uDamageLevels01.xy, uDamageLevels01.zw, uDamageLevels23.xy, uDamageLevels23.zw, vMaterialMaskSample.rgb);
  float fWearInfluence = fCurvature * fDurability;

  // Detail
  vec4 fvFinalDetails;
  if (uHasDetail) {
    fvFinalDetails = fourWayLerp4(tex3(uDetail, vTexcoord * uDetailScale.x, 0, uDetailSlices),
                                  tex3(uDetail, vTexcoord * uDetailScale.y, 1, uDetailSlices),
                                  tex3(uDetail, vTexcoord * uDetailScale.z, 2, uDetailSlices),
                                  tex3(uDetail, vTexcoord * uDetailScale.w, 3, uDetailSlices), vMaterialMaskSample.rgb);
  } else {
    fvFinalDetails = vec4(0.5, 0.5, 0.5, 0.5);
  }

  float fCurvatureWearBoost = fourWayLerp(uCurvatureWearBoost, vMaterialMaskSample.rgb);

  float fDamageAmount = fWearInfluence * cGrunge.a;
  fDamageAmount = clamp(fDamageAmount + fCurvatureWearBoost * fCurvature, 0.0, 1.0);
  float fWearAmount = fDamageAmount;
  fDamageAmount *= uWearProgress;
  fWearAmount *= uWearProgress * 4.0;
  fDamageAmount = sstep(fvDamageLevels.x, fvDamageLevels.y, fDamageAmount);
  // wear is a halo around the damage
  fWearAmount = sstep(fvDamageLevels.x, fvDamageLevels.y, fWearAmount);
  fWearAmount = clamp(fWearAmount, 0.0, 1.0) * (1.0 - fDamageAmount) * fvFinalDetails.b;
  float fDamageAndWearAmount = clamp(fDamageAmount + fWearAmount, 0.0, 1.0);

  float fDetail = mix(fvFinalDetails.g, fvFinalDetails.r, fDamageAndWearAmount);

  // Pattern
  vec4 cPattern = vec4(0.0, 0.0, 0.0, 1.0);
  vec4 vPatternSample = vec4(0.0);
  vec2 vPatternTexcoord = vec2(0.0);
  if (uUsePattern > 0) {
    vPatternTexcoord = xf(uPatternXf0, uPatternXf1, vTexcoord);
    vPatternTexcoord += (fDetail * 2.0 - 1.0) * uTexelSize * uPatternDetailInfluence;
    vPatternTexcoord.x *= (vTexcoord.x < 0.0) ? -1.0 : 1.0;
    vPatternSample = texture2D(uPattern, vPatternTexcoord);
    if (uUsePattern == 1 || uUsePattern == 3) {
      vec3 p0 = uPalette[uPatternColorIndices.x];
      vec3 p1 = uPalette[uPatternColorIndices.y];
      vec3 p2 = uPalette[uPatternColorIndices.z];
      vec3 p3 = uPalette[uPatternColorIndices.w];
      vec3 c = mix(p0, p1, vPatternSample.r);
      c = mix(c, p2, vPatternSample.g);
      c = mix(c, p3, vPatternSample.b);
      cPattern.rgb = c;
    } else {
      cPattern.rgb = toLinear(vPatternSample.rgb);   // custom paint is bound sRGB
    }
    cPattern.a = mix(1.0, (vPatternSample.a - 0.5) * 2.0 * uPatternPhongFactor + 1.0, uPatternPhongFactor);
  }

  vec4 cvPaletteColors[8];
  for (int i = 0; i < 8; i++) {
    if (genBase) {
      if (uUsePattern > 2) {
        cvPaletteColors[i] = mix(cPattern, vec4(uPalette[i], cPattern.a), fDamageAmount);
      } else {
        cvPaletteColors[i] = mix(cPattern, vec4(uPalette[i], 1.0), clamp(fDamageAmount + ((uPatternReplaceIndex != i) ? 1.0 : 0.0), 0.0, 1.0));
      }
    } else {
      cvPaletteColors[i] = vec4(1.0);
      if (uUsePattern > 2) {
        cvPaletteColors[i].a = cPattern.a;
      } else {
        cvPaletteColors[i].a = mix(cPattern.a, 1.0, clamp(fDamageAmount + ((uPatternReplaceIndex != i) ? 1.0 : 0.0), 0.0, 1.0));
      }
    }
  }

  // Sub-colour mask: the material mask's alpha, blurred over 9 taps, picks
  // the palette entry (floor(a * 8) - 1); then every entry that has any
  // weight is filled in fully when a later entry has weight too.
  float fvSubColorMask[8];
  for (int n = 0; n < 8; n++) fvSubColorMask[n] = 0.0;
  for (int i = 0; i < 9; i++) {
    float fSubColorMask = texture2D(uMaterialMask, vTexcoord + fvSampleOffset[i].xy * uTexelSize).a;
    int which = int(floor(fSubColorMask * 8.0)) - 1;
    for (int n = 0; n < 8; n++) {
      if (n == which) fvSubColorMask[n] += fvSampleOffset[i].z;
    }
  }
  for (int n = 0; n < 8; n++) {
    for (int q = 0; q < 8; q++) {
      if (q > n && fvSubColorMask[n] > 0.0 && fvSubColorMask[q] > 0.0) fvSubColorMask[n] = 1.0;
    }
  }

  vec4 cSubColor = mix(cvPaletteColors[0], cvPaletteColors[1], fvSubColorMask[0]);
  cSubColor = mix(cSubColor, cvPaletteColors[2], fvSubColorMask[1]);
  cSubColor = mix(cSubColor, cvPaletteColors[3], fvSubColorMask[2]);
  cSubColor = mix(cSubColor, cvPaletteColors[4], fvSubColorMask[3]);
  cSubColor = mix(cSubColor, cvPaletteColors[5], fvSubColorMask[4]);
  cSubColor = mix(cSubColor, cvPaletteColors[6], fvSubColorMask[5]);
  cSubColor = mix(cSubColor, cvPaletteColors[7], fvSubColorMask[6]);

  float fPatternMask = (1.0 - fDamageAmount);
  if (uUsePattern == 1) {
    if (uPatternReplaceIndex == 0) {
      for (int n = 0; n < 7; n++) fPatternMask *= 1.0 - fvSubColorMask[n];
    } else {
      for (int n = 0; n < 7; n++) {
        if (n == uPatternReplaceIndex - 1) fPatternMask *= fvSubColorMask[n];
      }
    }
  }

  float fPaintThickness = 0.0;
  if (uUsePattern == 1 || uUsePattern == 3) {
    fPaintThickness = (vPatternSample.r + vPatternSample.g + vPatternSample.b) * uPatternPaintThickness;
    if (uPatternPaintThickness > 0.0) {
      vec4 vPatternShadowSample = texture2D(uPattern, vPatternTexcoord, 0.5 + 0.1 * uPatternPaintThickness);
      float fPaintShadowPower = uPatternPaintThickness;
      float fPaintShadow = mix(pow(1.0 - vPatternShadowSample.r, fPaintShadowPower), 1.0, vPatternSample.r);
      fPaintShadow *= mix(pow(1.0 - vPatternShadowSample.g, fPaintShadowPower), 1.0, vPatternSample.g);
      fPaintShadow *= mix(pow(1.0 - vPatternShadowSample.b, fPaintShadowPower), 1.0, vPatternSample.b);
      fAO *= mix(1.0, fPaintShadow, fPatternMask);
    }
    fPatternMask *= clamp(fPaintThickness, 0.0, 1.0);
    fvFinalDetails.rgb = mix(fvFinalDetails.rgb, vec3(0.5, 0.5, 0.0), clamp(fPaintThickness, 0.0, 1.0) * fPatternMask);
    fDetail = mix(fDetail, 1.0, clamp(fPaintThickness, 0.0, 1.0) * fPatternMask);
  }

  if (genBase) {
    vec3 cFinalColor = cSubColor.rgb;
    float fDamageDetailSaturation = fourWayLerp(uDamageDetailSaturation, vMaterialMaskSample.rgb);
    float fSubColorLum = dot(g_lum, cSubColor.rgb);

    // Apply Curvature
    float dgc = fvFinalDetails.g * fCurvature;
    float fDetailCurvatureClean = (1.0 - abs(dFdx(dgc))) * (1.0 - abs(dFdy(dgc)));
    fDetailCurvatureClean *= clamp(abs(dFdx(dgc)) + abs(dFdy(dgc)), 0.0, 1.0);
    float drc = fvFinalDetails.r * fCurvature;
    float fDetailCurvatureDamaged = (1.0 - abs(dFdx(drc))) * (1.0 - abs(dFdy(drc)));
    fDetailCurvatureDamaged *= clamp(abs(dFdx(drc)) + abs(dFdy(drc)), 0.0, 1.0);
    float fDetailCurvature = mix(fDetailCurvatureClean, fDetailCurvatureDamaged, fDamageAmount);
    float msum = vMaterialMaskSample.r + vMaterialMaskSample.g + vMaterialMaskSample.b;
    fDetailCurvature *= 1.0 - clamp(abs(dFdx(msum)), 0.0, 1.0);
    fDetailCurvature *= 1.0 - clamp(abs(dFdy(msum)), 0.0, 1.0);

    // use a little curvature to exaggerate form
    cFinalColor = mix(cFinalColor, cFinalColor * fCurvature * 2.0, 0.5);
    // lighten sharp edges a little to highlight them
    cFinalColor = mix(cFinalColor, cFinalColor + cFinalColor * fDetailCurvature, 0.5);

    // Bleaching
    float fWearBleaching = fourWayLerp(uWearBleaching, vMaterialMaskSample.rgb);
    float fDamageBleaching = fourWayLerp(uDamageBleaching, vMaterialMaskSample.rgb);

    // Grime
    float fGrimeBrightnessAdjustment = fourWayLerp(uGrimeBrightness, vMaterialMaskSample.rgb);
    float fGrimeBrightness = dot(cGrunge.rgb, g_lum);
    float fGrimeDetailSaturation = fourWayLerp(uGrimeSaturation, vMaterialMaskSample.rgb);
    vec3 cGrime = colorize(cGrunge.rgb, cGrunge.rgb, fGrimeBrightness, fGrimeDetailSaturation);
    cGrime *= (1.0 + fGrimeBrightnessAdjustment);

    float fBleaching = mix(uWearProgress * fWear * fWearBleaching, fDamageBleaching, fDamageAndWearAmount);

    // Add some grunge even to pristine materials
    float fDetailGrungeFactor = fourWayLerp(uDetailGrungeFactor, vMaterialMaskSample.rgb);
    fDetailGrungeFactor = fDetailGrungeFactor * (1.0 + uWearProgress * fDetailGrungeFactor);
    vec3 cColorVariation = mix(cFinalColor, cFinalColor * cGrunge.rgb * 4.0, fDetailGrungeFactor * (1.0 - fDamageAndWearAmount));

    cFinalColor = mix(cColorVariation, cGrime * fDetail, fBleaching);

    float fBrightnessAdjustment = fourWayLerp(uDamageBrightness, vMaterialMaskSample.rgb);
    float fBrightness = dot(cFinalColor, g_lum);
    vec3 cFinalSaturation = colorize(cFinalColor, cSubColor.rgb, fBrightness, fDamageDetailSaturation);
    cFinalColor = mix(cFinalColor, cFinalSaturation * (1.0 + fBrightnessAdjustment), fDamageAndWearAmount);

    // Grunge
    float fGrungeAmount = sstep(0.45, 0.75, (1.0 - vAOSample.r * vAOSample.g * vAOSample.g) * uWearProgress) * (1.0 - fSubColorLum * 0.5);
    float fGrungeMax = fourWayLerp(uGrungeMax, vMaterialMaskSample.rgb);
    fGrungeAmount *= fGrungeMax;
    cFinalColor = mix(cFinalColor, cGrunge.rgb * cFinalColor, fGrungeAmount);

    // AO
    cFinalColor = mix(cFinalColor * cFinalColor * fAO, cFinalColor, fAO);
    cFinalColor = mix(cFinalColor * cFinalColor * fDetail * 2.0, cFinalColor, fDetail);

    fBrightness = dot(cFinalColor, g_lum);
    vec3 cMottleColor1 = vec3(0.6, 1.0, 0.0);
    vec3 cMottleColor2 = vec3(0.2, 0.6, 1.0);
    if ((cFinalColor.r > cFinalColor.g) && (cFinalColor.r > cFinalColor.b)) {
      cMottleColor1 += cFinalColor.brg;
      cMottleColor2 += cFinalColor.bgr;
    } else if ((cFinalColor.g > cFinalColor.r) && (cFinalColor.g > cFinalColor.b)) {
      cMottleColor1 += cFinalColor.brg;
      cMottleColor2 += cFinalColor.gbr;
    }
    float fSaturation = pow((1.0 - fSubColorLum), 3.5) * 0.3;
    fSaturation += length(cFinalColor - vec3(fBrightness)) * 0.15 + 0.05;
    vec3 fvMottle = uHasNoise ? texture2D(uNoise, vTexcoord * 2.0).rgb : vec3(0.5);
    float fAOMottle = pow(vAOSample.g, 8.0);
    fvMottle.r = clamp(fAOMottle * fvMottle.r, 0.0, 1.0);
    fvMottle.b = clamp(fvMottle.b * (0.5 + fAOMottle * 0.5), 0.0, 1.0);
    cFinalColor = mix(mix(colorize(cFinalColor, cMottleColor2, fBrightness, fSaturation),
                          colorize(cFinalColor, cMottleColor1, fBrightness, fSaturation), fvMottle.r),
                      cFinalColor, fvMottle.b);
    cFinalColor = clamp(cFinalColor, 0.0, 1.0);
    vBaseTextureSample.rgb = cFinalColor;
  }

  // Damage edges (normal, and the base's alpha masks)
  float fDamageNormalEdgeDepth = fourWayLerp(uDamageNormalEdgeDepth, vMaterialMaskSample.rgb);
  vec2 fvDamageEdgeNormal = vec2(0.0);
  float fPaintModifier = 1.0;
  if (uUsePattern == 1 || uUsePattern == 3) {
    fPaintModifier = 1.0 + fPatternMask * uPatternPaintThickness;
  }
  float fDamageEdgeMask = 0.0;
  for (int o = 0; o < 2; o++) {
    for (int n = 0; n < 2; n++) {
      vec2 fvSampleOffset2 = vec2(float(o * 2 - 1), float(n * 2 - 1));
      vec2 vSampleTexcoord = fvGrungeTexcoord + fvSampleOffset2 * uTexelSize * fDamageNormalEdgeDepth * fPaintModifier;
      vec4 gs = vec4(sampleGrunge(vSampleTexcoord, 0).a, sampleGrunge(vSampleTexcoord, 1).a,
                     sampleGrunge(vSampleTexcoord, 2).a, sampleGrunge(vSampleTexcoord, 3).a);
      float fGrungeSample = fourWayLerp(gs, vMaterialMaskSample.rgb);
      fGrungeSample *= fWearInfluence;
      fGrungeSample = clamp(fGrungeSample + fCurvatureWearBoost * fCurvature, 0.0, 1.0);
      fGrungeSample *= uWearProgress;
      fGrungeSample = sstep(fvDamageLevels.x, fvDamageLevels.y, fGrungeSample);
      fvDamageEdgeNormal -= (fDamageAmount - fGrungeSample) * fvSampleOffset2;
      fDamageEdgeMask += abs(fDamageAmount - fGrungeSample);
    }
  }
  fDamageEdgeMask = fDamageEdgeMask * 0.25;

  if (genNormal) {
    fvDamageEdgeNormal = vec2(dot(fvDamageEdgeNormal, uGrungeRot0.xy), dot(fvDamageEdgeNormal, uGrungeRot1.xy));
    vec3 fvFinalNormal = vNormalSample.xyz * 2.0 - 1.0;

    // Detail normals
    vec4 fvDetailNormal;
    if (uHasDetailNormal) {
      fvDetailNormal = fourWayLerp4(tex3(uDetailNormal, vTexcoord * uDetailScale.x, 0, uDetailNormalSlices),
                                    tex3(uDetailNormal, vTexcoord * uDetailScale.y, 1, uDetailNormalSlices),
                                    tex3(uDetailNormal, vTexcoord * uDetailScale.z, 2, uDetailNormalSlices),
                                    tex3(uDetailNormal, vTexcoord * uDetailScale.w, 3, uDetailNormalSlices), vMaterialMaskSample.rgb);
    } else {
      fvDetailNormal = vec4(0.5);
    }
    vec2 fvDetailNormalDamage = fvDetailNormal.zw * 2.0 - 1.0;
    vec2 fvDetailNormalClean = fvDetailNormal.xy * 2.0 - 1.0;
    float fDetailNormalDepth = fourWayLerp(uDetailNormalDepth, vMaterialMaskSample.rgb);
    vec2 detailXY = mix(fvDetailNormalClean, fvDetailNormalDamage, fDamageAmount) * fDetailNormalDepth;

    vec2 fvPaintEdgeNormal = vec2(0.0);
    if (uUsePattern == 1 || uUsePattern == 3) {
      for (int m = 0; m < 2; m++) {
        for (int n = 0; n < 2; n++) {
          vec2 fvSampleOffset2 = vec2(float(m * 2 - 1), float(n * 2 - 1));
          vec3 fvPaintSample = texture2D(uPattern, vPatternTexcoord + fvSampleOffset2 * uTexelSize * uPatternPaintThickness * 2.0).rgb;
          float fPaintSample = (fvPaintSample.r + fvPaintSample.g + fvPaintSample.b);
          fvPaintEdgeNormal += (fPaintThickness - fPaintSample) * fvSampleOffset2;
        }
      }
      fvPaintEdgeNormal = vec2(dot(fvPaintEdgeNormal, uPatternRot0.xy), dot(fvPaintEdgeNormal, uPatternRot1.xy));
      fvPaintEdgeNormal.x *= uFlipFixup;
      if (vTexcoord.x < 0.0) fvPaintEdgeNormal.x *= -1.0;
      detailXY = mix(detailXY, vec2(0.0), min(pow(clamp(fPatternMask * uPatternPaintThickness, 0.0, 1.0), 0.5), 0.9));
      fvPaintEdgeNormal *= fPatternMask * uPatternPaintThickness;
      fDamageNormalEdgeDepth += fPatternMask * uPatternPaintThickness;
    }

    fvDamageEdgeNormal *= fDamageNormalEdgeDepth;
    vec2 fvEdgeNormals = mix(fvPaintEdgeNormal, fvDamageEdgeNormal, fDamageAmount);
    vec3 outN = fvFinalNormal;
    outN.xy += detailXY;
    outN.xy += fvEdgeNormals;
    vNormalSample.xyz = normalize(outN) * 0.5 + 0.5;
  }

  // Phong / env masks
  bool normalAlphaPhong = genNormal && !uBaseAlphaPhongMask;
  bool baseAlphaPhong = genBase && uBaseAlphaPhongMask;
  bool baseAlphaEnv = genBase && uBaseAlphaEnvMask && !uBaseAlphaPhongMask;
  bool normalAlphaEnv = genNormal && uBaseAlphaPhongMask && uBumpAlphaEnvMask;

  float fDetailGrungePhongFactor = fourWayLerp(uDetailGrungeFactor, vMaterialMaskSample.rgb);
  fDetailGrungePhongFactor = clamp(uWearProgress + fDetailGrungePhongFactor, 0.0, 1.0);
  fDetailGrungePhongFactor = mix(1.0, dot(cGrunge.rgb, g_lum), fDetailGrungePhongFactor);

  if (baseAlphaPhong || normalAlphaPhong) {
    float fWearDetailPhongBoost = fourWayLerp(uWearDetailPhongBoost, vMaterialMaskSample.rgb);
    float fDamageEdgePhongBoost = fourWayLerp(uDamageEdgePhongBoost, vMaterialMaskSample.rgb);
    float fDetailSpec = fourWayLerp(uDetailSpecBoost, vMaterialMaskSample.rgb) * fvFinalDetails.a;
    float fDamageDetailSpec = fourWayLerp(uDamageDetailSpecBoost, vMaterialMaskSample.rgb) * fvFinalDetails.r;
    fDetailSpec = mix(fDetailSpec, fDamageDetailSpec, fDamageAmount);
    fDetailSpec *= fDetailGrungePhongFactor;
    fDetailSpec = mix(fDetailSpec, fDetailSpec * fWearDetailPhongBoost, fWearAmount);
    fDetailSpec = mix(fDetailSpec, fDetailSpec * fDamageEdgePhongBoost, fDamageEdgeMask);
    fDetailSpec *= cSubColor.a;
    fDetailSpec = clamp(fDetailSpec, 0.0, 1.0);
    if (baseAlphaPhong) vBaseTextureSample.a = fAO * fAO * fDetailSpec;
    else vNormalSample.a = fAO * fAO * fDetailSpec;
  }
  if (baseAlphaEnv || normalAlphaEnv) {
    float fWearDetailEnvBoost = fourWayLerp(uWearDetailEnvBoost, vMaterialMaskSample.rgb);
    float fDamageEdgeEnvBoost = fourWayLerp(uDamageEdgeEnvBoost, vMaterialMaskSample.rgb);
    fWearDetailEnvBoost = abs(fWearDetailEnvBoost) * (fWearDetailEnvBoost < 0.0 ? 1.0 - fWear * fvFinalDetails.b : fWear * fvFinalDetails.b);
    float fDetailEnv = fourWayLerp(uDetailEnvBoost, vMaterialMaskSample.rgb) * fvFinalDetails.a;
    float fDamageDetailEnv = fourWayLerp(uDamageDetailEnvBoost, vMaterialMaskSample.rgb) * fvFinalDetails.r;
    fDetailEnv = mix(fDetailEnv, fDamageDetailEnv, fDamageAmount);
    fDetailEnv *= fDetailGrungePhongFactor;
    fDetailEnv = mix(fDetailEnv, fDetailEnv * fWearDetailEnvBoost, fWearAmount);
    fDetailEnv = mix(fDetailEnv, fDetailEnv * fDamageEdgeEnvBoost, fDamageEdgeMask);
    fDetailEnv *= cSubColor.a;
    fDetailEnv = clamp(fDetailEnv, 0.0, 1.0);
    if (baseAlphaEnv) vBaseTextureSample.a = fAO * fAO * fDetailEnv;
    else vNormalSample.a = fAO * fAO * fDetailEnv;
  }

  gl_FragColor = genBase ? vBaseTextureSample : vNormalSample;
}
`;

// -- parameters -----------------------------------------------------------------

function num(params: Record<string, string> | undefined, key: string, fallback: number): number {
  const raw = params?.[key];
  if (raw === undefined) return fallback;
  const v = parseFloat(raw.replace(/[\[\]{}]/g, '').trim());
  return Number.isFinite(v) ? v : fallback;
}

function vec4(params: Record<string, string> | undefined, key: string, fallback: [number, number, number, number]): THREE.Vector4 {
  const raw = params?.[key];
  if (raw === undefined) return new THREE.Vector4(...fallback);
  const parts = raw.replace(/[\[\]{}]/g, '').trim().split(/[\s,]+/).map(parseFloat).filter(Number.isFinite);
  if (parts.length === 0) return new THREE.Vector4(...fallback);
  // a lone number applies to every material type (customcharacter.cpp sets $detailscale that way)
  if (parts.length === 1) return new THREE.Vector4(parts[0], parts[0], parts[0], parts[0]);
  const v = [...fallback] as [number, number, number, number];
  for (let i = 0; i < 4 && i < parts.length; i++) {
    const n = parts[i];
    if (n !== undefined) v[i] = n;
  }
  return new THREE.Vector4(...v);
}

/**
 * One 0-1 sRGB channel to linear with the sRGB curve, as the game's
 * SrgbGammaToLinear does for the kit colours (12 Oct 2026; was pow 2.2).
 */
export function srgbChannelToLinear(c: number): number {
  const x = Math.max(0, c);
  return x <= 0.04045 ? x / 12.92 : Math.pow((x + 0.055) / 1.055, 2.4);
}

function colour(params: Record<string, string> | undefined, key: string): THREE.Vector3 {
  const raw = params?.[key];
  const parts = (raw ?? '').replace(/[\[\]{}]/g, '').trim().split(/[\s,]+/).map(parseFloat).filter(Number.isFinite);
  if (parts.length < 3) return new THREE.Vector3(0.5, 0.5, 0.5);
  // 0-255 sRGB, as the shader's SrgbGammaToLinear(x / 255)
  return new THREE.Vector3(...(parts.slice(0, 3).map((c) => srgbChannelToLinear(c / 255)) as [number, number, number]));
}

export interface GloveTextures {
  bump: THREE.Texture | null;
  masks1: THREE.Texture | null;
  materialMask: THREE.Texture | null;
  ao: THREE.Texture | null;
  grunge: THREE.Texture | null;
  detail: THREE.Texture | null;
  detailNormal: THREE.Texture | null;
  pattern: THREE.Texture | null;
  noise: THREE.Texture | null;
}

/**
 * The composite's uniforms for one hand, as customcharacter.cpp sets its
 * constants: VMT keys to registers, palette colours to linear, pattern
 * indices made zero-based, wear raised to $wearexponent.
 */
export function gloveUniforms(
  info: ItemPreviewMaterial,
  glove: ItemPreviewGlove,
  textures: GloveTextures,
  wear: number,
  slices: (t: THREE.Texture | null) => number,
  transform: (scale: number, tx: number, ty: number, degrees: number, rotateDecimals: number) => [THREE.Vector4, THREE.Vector4],
) {
  const p = glove.params;
  const place = glove.placement;
  const painted = p !== undefined && place !== undefined;

  // pattern transform: scale x flips for the mirrored hand
  const patternScaleX = (place?.patternScale ?? 1) * (glove.mirror ? -1 : 1);
  const patternScaleY = place?.patternScale ?? 1;
  const flipFixup = glove.mirror ? -1 : 1;
  const patternXf = painted
    ? transformXY(transform, patternScaleX, patternScaleY, place.offsetX, place.offsetY, place.rotation)
    : transform(1, 0, 0, 0, 6);
  const grungeXf = painted
    ? transform(place.grungeScale, place.grungeOffsetX, place.grungeOffsetY, place.grungeRotation, 6)
    : transform(1, 0, 0, 0, 6);
  // "scale 1 1 translate 0 0 rotate <fixup>": only the rotation part is read
  let patternFixup = painted ? (-place.rotation * flipFixup) % 360 : 0;
  if (patternFixup < 0) patternFixup += 360;
  let grungeFixup = painted ? -place.grungeRotation % 360 : 0;
  if (grungeFixup < 0) grungeFixup += 360;
  const patternRot = transform(1, 0, 0, patternFixup, 6);
  const grungeRot = transform(1, 0, 0, grungeFixup, 6);

  const hasPattern = textures.pattern !== null;
  const customPaint = num(p, '$custompaintjob', 0) > 0;
  const alloverPaint = num(p, '$alloverpaintjob', 0) > 0;
  const usePattern = (hasPattern ? 1 : 0) + (hasPattern && customPaint ? 1 : 0) + (hasPattern && alloverPaint ? 2 : 0);
  const indices = vec4(p, '$patterncolorindices', [1, 2, 3, 4]);
  const clampIndex = (v: number) => Math.min(7, Math.max(0, Math.round(v) - 1));
  const palette: THREE.Vector3[] = [];
  for (let i = 1; i <= 8; i++) palette.push(colour(p, `$palettecolor${i}`));
  const wearExponent = num(p, '$wearexponent', 1);
  const wearProgress = Math.pow(Math.min(1, Math.max(0, wear)), wearExponent);

  // The character shader's mask rules (character.cpp / customcharacter.cpp).
  const baseAlphaPhongMask = glove.baseAlphaPhongMask;
  let baseAlphaEnvMask = baseAlphaPhongMask || glove.baseAlphaEnvMask;
  const bumpAlphaEnvMask = glove.bumpAlphaEnvMask;
  baseAlphaEnvMask = baseAlphaEnvMask && !bumpAlphaEnvMask;

  const metalness = vec4(p, '$detailmetalness', [1, 1, 1, 1]);
  metalness.clampScalar(0, 1);

  return {
    uMode: { value: 0 },
    uBump: { value: textures.bump }, uHasBump: { value: textures.bump !== null },
    uMasks1: { value: textures.masks1 }, uHasMasks1: { value: textures.masks1 !== null },
    uMaterialMask: { value: textures.materialMask },
    uAo: { value: textures.ao }, uHasAo: { value: textures.ao !== null },
    uGrunge: { value: textures.grunge }, uHasGrunge: { value: textures.grunge !== null }, uGrungeSlices: { value: slices(textures.grunge) },
    uDetail: { value: textures.detail }, uHasDetail: { value: textures.detail !== null }, uDetailSlices: { value: slices(textures.detail) },
    uDetailNormal: { value: textures.detailNormal }, uHasDetailNormal: { value: textures.detailNormal !== null }, uDetailNormalSlices: { value: slices(textures.detailNormal) },
    uPattern: { value: textures.pattern }, uUsePattern: { value: usePattern },
    uNoise: { value: textures.noise }, uHasNoise: { value: textures.noise !== null },
    uBaseAlphaPhongMask: { value: baseAlphaPhongMask },
    uBaseAlphaEnvMask: { value: baseAlphaEnvMask },
    uBumpAlphaEnvMask: { value: bumpAlphaEnvMask },
    uDetailScale: { value: vec4(p, '$detailscale', [4, 4, 4, 4]) },
    uDetailSpecBoost: { value: vec4(p, '$detailphongboost', [1, 1, 1, 1]) },
    uDamageDetailSpecBoost: { value: vec4(p, '$damagedetailphongboost', [1, 1, 1, 1]) },
    uDetailEnvBoost: { value: vec4(p, '$detailenvboost', [1, 1, 1, 1]) },
    uDamageDetailEnvBoost: { value: vec4(p, '$damagedetailenvboost', [0, 0, 0, 0]) },
    uDetailPhongAlbedoTint: { value: vec4(p, '$detailphongalbedotint', [0, 0, 0, 0]) },
    uDetailWarpIndex: { value: vec4(p, '$detailwarpindex', [0, 0, 0, 0]) },
    uDetailMetalness: { value: metalness },
    uDetailNormalDepth: { value: vec4(p, '$detailnormaldepth', [1, 1, 1, 1]) },
    uDamageNormalEdgeDepth: { value: vec4(p, '$damagenormaledgedepth', [1, 1, 1, 1]) },
    uDamageLevels01: { value: levels(p, '$damagelevels1', '$damagelevels2') },
    uDamageLevels23: { value: levels(p, '$damagelevels3', '$damagelevels4') },
    uPatternXf0: { value: patternXf[0] }, uPatternXf1: { value: patternXf[1] },
    uPatternColorIndices: { value: new THREE.Vector4(clampIndex(indices.x), clampIndex(indices.y), clampIndex(indices.z), clampIndex(indices.w)) },
    uWearProgress: { value: wearProgress },
    uPatternDetailInfluence: { value: num(p, '$patterndetailinfluence', 32) },
    uTexelSize: { value: 1 / 1024 },
    uPatternReplaceIndex: { value: hasPattern ? Math.min(7, Math.max(0, Math.round(num(p, '$patternreplaceindex', 1)) - 1)) : -1 },
    uPalette: { value: palette },
    uGrungeXf0: { value: grungeXf[0] }, uGrungeXf1: { value: grungeXf[1] },
    uWearBleaching: { value: vec4(p, '$grime', [0.25, 0.25, 0.25, 0.25]) },
    uWearDetailPhongBoost: { value: vec4(p, '$weardetailphongboost', [0, 0, 0, 0]) },
    uWearDetailEnvBoost: { value: vec4(p, '$weardetailenvboost', [0, 0, 0, 0]) },
    uDamageEdgePhongBoost: { value: vec4(p, '$damageedgephongboost', [0, 0, 0, 0]) },
    uDamageEdgeEnvBoost: { value: vec4(p, '$damageedgeenvboost', [0, 0, 0, 0]) },
    uCurvatureWearBoost: { value: vec4(p, '$curvaturewearboost', [0, 0, 0, 0]) },
    uCurvatureWearPower: { value: vec4(p, '$curvaturewearpower', [1, 1, 1, 1]) },
    uDamageDetailSaturation: { value: vec4(p, '$damagedetailsaturation', [0, 0, 0, 0]) },
    uDamageBleaching: { value: vec4(p, '$damagegrunge', [0.25, 0.25, 0.25, 0.25]) },
    uDetailGrungeFactor: { value: vec4(p, '$detailgrunge', [0, 0, 0, 0]) },
    uPatternPhongFactor: { value: num(p, '$patternphongfactor', 0) },
    uPatternPaintThickness: { value: num(p, '$patternpaintthickness', 0) },
    uFlipFixup: { value: flipFixup },
    uDamageBrightness: { value: vec4(p, '$damagedetailbrightnessadjustment', [0, 0, 0, 0]) },
    uGrungeMax: { value: vec4(p, '$grungemax', [1, 1, 1, 1]) },
    uGrimeSaturation: { value: vec4(p, '$grimesaturation', [0, 0, 0, 0]) },
    uGrimeBrightness: { value: vec4(p, '$grimebrightnessadjustment', [0, 0, 0, 0]) },
    uGrungeRot0: { value: grungeRot[0] }, uGrungeRot1: { value: grungeRot[1] },
    uPatternRot0: { value: patternRot[0] }, uPatternRot1: { value: patternRot[1] },
    uBaseRT: { value: null as THREE.Texture | null },
    uNormalRT: { value: null as THREE.Texture | null },
    uMasksRT: { value: null as THREE.Texture | null },
    uPhongBoost: { value: info.phongBoost > 0 ? info.phongBoost : 1 },
    uPhongAlbedoBoost: { value: (info.phongAlbedoBoost ?? -1) > 0 ? (info.phongAlbedoBoost as number) : (info.phongBoost > 0 ? info.phongBoost : 1) },
    uHasEnvmap: { value: glove.envmap },
    uEnvmapStrength: { value: Math.min(1, envmapLuminance(glove) * 1.5) },
  };
}

/** The $envmaptint's brightness (0.299/0.587/0.114), 1 for a hand without one. */
export function envmapLuminance(glove: ItemPreviewGlove): number {
  const t = glove.envmapTint;
  if (!glove.envmap || !t) return 1;
  return Math.max(0, 0.299 * t[0] + 0.587 * t[1] + 0.114 * t[2]);
}

function levels(p: Record<string, string> | undefined, a: string, b: string): THREE.Vector4 {
  const la = vec4(p, a, [0, 1, 0, 1]);
  const lb = vec4(p, b, [0, 1, 0, 1]);
  return new THREE.Vector4(la.x, la.y, lb.x, lb.y);
}

// "scale sx sy translate tx ty rotate r" with different x and y scales (the
// mirrored hand): the same engine matrix, built with the uniform-scale
// helper and the x row flipped afterwards, which is what a negative x scale
// amounts to there (S(sx, sy) * R: first row times sx).
function transformXY(
  transform: (scale: number, tx: number, ty: number, degrees: number, rotateDecimals: number) => [THREE.Vector4, THREE.Vector4],
  sx: number, sy: number, tx: number, ty: number, degrees: number,
): [THREE.Vector4, THREE.Vector4] {
  if (sx === sy) return transform(sx, tx, ty, degrees, 6);
  // Rebuild cmaterial.cpp's product with the two scales (and its aliasing
  // bug in Vector2DRotate) rather than guess from the uniform case.
  const two = (x: number) => Math.round(x * 100) / 100;
  sx = two(sx); sy = two(sy); tx = two(tx); ty = two(ty); degrees = Math.round(degrees * 1e6) / 1e6;
  const r = THREE.MathUtils.degToRad(degrees);
  const c = Math.cos(r), s = Math.sin(r);
  const ix = sx !== 0 ? 0.5 / sx : 0.5, iy = sy !== 0 ? 0.5 / sy : 0.5;
  const ca = Math.cos(-r), sa = Math.sin(-r);
  const ox = ix * ca - iy * sa;
  const oy = ox * sa + iy * ca;
  const cx = sx * (c * ox - s * oy) + tx - 0.5;
  const cy = sy * (s * ox + c * oy) + ty - 0.5;
  return [new THREE.Vector4(sx * c, -sx * s, 0, cx), new THREE.Vector4(sy * s, sy * c, 0, cy)];
}
