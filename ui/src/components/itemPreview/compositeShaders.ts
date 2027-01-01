/**
 * The shaders that paint a skin and a sticker, ports of the game's own.
 * Split out of scene.ts on 19 Dec 2026, which has the whole story.
 */

// -- composite shader ------------------------------------------------------

// Two ways to run the composite:
//  * the QUAD pass covers every texel of the sheet from its uv alone;
//  * the MESH pass draws the weapon's own triangles INTO uv space, so every
//    texel the model actually uses also knows its model-space position and
//    normal. That is what triplanar ("spray-paint") styles need, and it is
//    the standard way to bake into a texture. It leaves uv seams untouched,
//    which is why the quad pass runs first underneath it.
export const COMPOSITE_VERTEX_QUAD = /* glsl */ `
varying vec2 vUv;
varying vec3 vPos;
varying vec3 vNrm;
void main() {
  vUv = uv;
  vPos = vec3(0.0);
  vNrm = vec3(0.0);
  gl_Position = vec4(position.xy, 0.0, 1.0);
}
`;

export const COMPOSITE_VERTEX_MESH = /* glsl */ `
uniform vec3 uCenter;
varying vec2 vUv;
varying vec3 vPos;
varying vec3 vNrm;
void main() {
  vUv = uv;
  vPos = position + uCenter;
  vNrm = normal;
  gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
`;

export const COMPOSITE_FRAGMENT = /* glsl */ `
precision highp float;
varying vec2 vUv;
varying vec3 vPos;
varying vec3 vNrm;

// ---------------------------------------------------------------------------
// A port of CS:GO's CustomWeapon compositing shader (customweapon_ps20b.fxc)
// and the material set-up around it (cs_custom_weapon_visualsdata_processor,
// customweapon_dx9_helper), onto three.js. Variable names follow the
// original where it helps to compare. The game runs this twice, once for the
// diffuse sheet and once for the exponent sheet; here uMode picks which.
//
// Inputs, as the game names them:
//   ao      "_ao.vtf"    r = cavity, g = ambient occlusion, b = modulation,
//                        a = paint blend (1 = this part never takes a finish)
//   masks   "_masks.vtf" the paint-by-number regions
//   wear    paint_wear   g = scratches
//   grunge  gun_grunge   rgb = grime, a = specular mask
//   pattern the kit's pattern (sRGB for custom/antiqued/gunsmith, raw otherwise)
//   base    the weapon's diffuse (or the kit's simplified override), a = spec mask
//   exp     the weapon's "_exponent" sheet: r = exponent, g = phong-albedo tint
// ---------------------------------------------------------------------------

uniform sampler2D uBase;     uniform bool uHasBase;
uniform sampler2D uPattern;  uniform bool uHasPattern;
uniform sampler2D uAo;       uniform bool uHasAo;
uniform sampler2D uMasks;    uniform bool uHasMasks;
uniform sampler2D uWearTex;  uniform bool uHasWearTex;
uniform sampler2D uGrunge;   uniform bool uHasGrunge;
uniform sampler2D uExp;      uniform bool uHasExp;
uniform sampler2D uPos;      uniform bool uHasPos;      // "_pos": object-space position, HDR-packed
uniform sampler2D uSurface;  uniform bool uHasSurface;  // "_surface": object-space normal

uniform bool uPainted;
uniform bool uHasGeometry;    // mesh pass: vPos / vNrm are real
uniform int uStyle;
uniform vec3 uColor0, uColor1, uColor2, uColor3;   // linear
uniform vec4 uPatternXf0, uPatternXf1;             // Source texture transform rows
uniform vec4 uWearXf0, uWearXf1;
uniform vec4 uGrungeXf0, uGrungeXf1;
uniform float uWearAmt;        // $wearprogress: the item's float, as stored
uniform float uPaintExponent;  // phongexponent / 255
uniform float uPaintIntensity; // phongintensity / 255 (after the VMT's phongboost)
uniform float uPhongAlbedoFactor; // the composite's $phongalbedofactor
uniform float uAlbedoBoost;    // the drawn material's $phongalbedoboost
uniform bool uAlbedoTint;      // ... and whether it tints its specular with the albedo at all
uniform float uBaseExponent;   // the weapon's $phongexponent / 255, when it has no sheet
uniform float uPhongBoost;     // the weapon VMT's $phongboost
uniform int uMode;             // 0 = diffuse (rgb) + spec mask (a); 1 = surface for PBR
uniform bool uKeepAlpha;       // stickers: the art's alpha is a cut-out
uniform float uScrape;         // sticker wear, 0..1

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

// HLSL's smoothstep, which the original leans on with REVERSED edges
// (smoothstep(0.58, 0.56, x) as a falling ramp). GLSL leaves that undefined,
// so the formula is spelled out.
float sstep(float e0, float e1, float x) {
  float t = clamp((x - e0) / (e1 - e0), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float noise(vec2 p) {
  vec2 i = floor(p), f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash(i), hash(i + vec2(1, 0)), u.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), u.x), u.y);
}

vec2 xf(vec4 r0, vec4 r1, vec2 uv) {
  return vec2(dot(uv, r0.xy) + r0.w, dot(uv, r1.xy) + r1.w);
}

void main() {
  vec2 baseUV = vUv;
  vec2 patternUV = xf(uPatternXf0, uPatternXf1, baseUV);
  vec2 wearUV = xf(uWearXf0, uWearXf1, baseUV);
  vec2 grungeUV = xf(uGrungeXf0, uGrungeXf1, baseUV);

  vec4 cBase = uHasBase ? texture2D(uBase, baseUV) : vec4(0.5, 0.5, 0.5, 0.0);
  vec4 cExp = uHasExp ? texture2D(uExp, baseUV) : vec4(uBaseExponent, 0.0, 0.0, 1.0);
  vec3 baseLinear = toLinear(cBase.rgb);

  vec3 outRgb = baseLinear;
  float outSpecMask = cBase.a;
  vec4 outExp = cExp;

  if (uPainted) {
    vec4 fvAoSrc = uHasAo ? texture2D(uAo, baseUV) : vec4(1.0, 1.0, 0.0, 0.0);
    fvAoSrc.rgb = toLinear(fvAoSrc.rgb);   // the game binds it sRGB
    float flCavity = fvAoSrc.r;
    vec4 fvMasks = uHasMasks ? texture2D(uMasks, baseUV) : vec4(1.0, 0.0, 0.0, 1.0);

    float flPaintBlend = fvAoSrc.a;
    float flPaintWear = uHasWearTex ? texture2D(uWearTex, wearUV).g : 0.5;
    vec4 fvPattern = vec4(0.0, 0.0, 0.0, 1.0);
    bool patternStyle = uStyle == 2 || uStyle == 5 || uStyle == 7 || uStyle == 9 || uStyle == 8;
    if (uHasPattern && patternStyle) {
      fvPattern = texture2D(uPattern, patternUV);
      if (uStyle == 7 || uStyle == 8 || uStyle == 9) fvPattern.rgb = toLinear(fvPattern.rgb);
    }

    if (uStyle != 8) {
      flPaintBlend += flPaintWear * flCavity;
      flPaintBlend *= uWearAmt * 6.0 + 1.0;
      if (uStyle == 2 || uStyle == 5 || uStyle == 7 || uStyle == 9) {
        float flCuttableArea = 1.0;
        if (uStyle == 2 || uStyle == 5) flCuttableArea = 1.0 - clamp(fvMasks.g + fvMasks.b, 0.0, 1.0);
        // cut through
        flPaintBlend += sstep(0.5, 0.6, fvPattern.a) * sstep(1.0, 0.9, fvPattern.a);
        if (uStyle == 5) {
          fvPattern.a = clamp(fvPattern.a * 2.0, 0.0, 1.0);
        } else if (uStyle == 9) {
          flPaintBlend *= max(1.0 - flCuttableArea, sstep(0.0, 0.5, fvPattern.a));
          fvPattern.a = mix(fvPattern.a, clamp(fvPattern.a * 2.0, 0.0, 1.0), fvMasks.r);
        } else {
          // indestructible paint
          flPaintBlend *= max(1.0 - flCuttableArea, sstep(0.0, 0.5, fvPattern.a));
        }
      }
    }
    float flPaintExpBlend = flPaintBlend;
    if (uStyle == 4 || uStyle == 5 || uStyle == 6) {
      flPaintExpBlend = sstep(0.99, 1.0, flPaintBlend);
    }

    // paint wears off in layers (hydrographic, spray-paint)
    vec3 fvPaintEdges = vec3(1.0);
    if (uStyle == 2 || uStyle == 3) {
      vec3 spread = vec3(0.06 * uWearAmt);
      spread.y *= 2.0;
      spread.z *= 3.0;
      fvPaintEdges.x = sstep(0.58, 0.56 - spread.x, flPaintBlend);
      fvPaintEdges.y = sstep(0.56 - spread.x, 0.54 - spread.y, flPaintBlend);
      fvPaintEdges.z = sstep(0.54 - spread.y, 0.52 - spread.z, flPaintBlend);
    }

    if (uStyle != 8 && uStyle != 9) {
      flPaintBlend = sstep(0.58, 0.68, flPaintBlend);
    } else if (uStyle == 9) {
      flPaintBlend = mix(sstep(0.58, 0.68, flPaintBlend), flPaintBlend, fvMasks.r);
    }

    float flPaintEdges = 0.0;
    if (uStyle == 4 || uStyle == 5 || uStyle == 6) {
      flPaintEdges = sstep(0.0, 0.01, flPaintBlend);
    }

    // ---- exponent sheet -------------------------------------------------
    vec4 cPaintExp = cExp;
    if (uStyle == 4 || uStyle == 5 || uStyle == 6 || uStyle == 8 || uStyle == 9) {
      float expBlend;
      if (uStyle == 8) {
        expBlend = 1.0 - step(flPaintExpBlend, 0.996) * fvMasks.r;
      } else if (uStyle == 9) {
        expBlend = mix(flPaintBlend, 1.0 - step(flPaintExpBlend, 0.996), fvMasks.r);
      } else {
        expBlend = clamp(1.0 + flPaintExpBlend - fvMasks.r, 0.0, 1.0);
      }
      if (uStyle == 5) {
        float flPatternExponentBlend = max(max(fvMasks.g, fvMasks.b), expBlend);
        cPaintExp.r = mix(fvPattern.a, cExp.r, flPatternExponentBlend);
      } else if (uStyle == 9) {
        cPaintExp.r = mix(uPaintExponent, fvPattern.a, fvMasks.r);
        cPaintExp.r = mix(cPaintExp.r, cExp.r, expBlend);
      } else {
        cPaintExp.r = mix(uPaintExponent, cExp.r, expBlend);
      }
      if (uStyle == 9) {
        cPaintExp.g = clamp(fvMasks.r + expBlend * cExp.g, 0.0, 1.0);
      } else {
        cPaintExp.g = mix(1.0, cExp.g, expBlend);
      }
    } else {
      cPaintExp = mix(vec4(uPaintExponent, 0.0, 0.0, 1.0), cExp, flPaintBlend);
    }
    cPaintExp.a = 1.0;
    outExp = cPaintExp;

    // ---- diffuse sheet --------------------------------------------------
    vec3 cPaint = uColor0;
    float flAo = fvAoSrc.g;

    vec4 cGrunge = uHasGrunge ? texture2D(uGrunge, grungeUV) : vec4(1.0);
    cGrunge.rgb = toLinear(cGrunge.rgb);
    float flGrunge = cGrunge.r * cGrunge.g * cGrunge.b;
    cGrunge = mix(vec4(1.0), cGrunge, pow(1.0 - flCavity, 4.0) * 0.25 + 0.75 * uWearAmt);

    if (uStyle == 1) {
      cPaint = mix(cPaint, uColor1, fvMasks.r);
      cPaint = mix(cPaint, uColor2, fvMasks.g);
      cPaint = mix(cPaint, uColor3, fvMasks.b);
    }
    if (uStyle == 2 || uStyle == 5) {
      cPaint = mix(mix(mix(uColor0, uColor1, fvPattern.r), uColor2, fvPattern.g), uColor3, fvPattern.b);
      cPaint = mix(cPaint, uColor2, fvMasks.g);
      cPaint = mix(cPaint, uColor3, fvMasks.b);
    }
    if (uStyle == 3 || uStyle == 6) {
      // spray-paint via box map based on the mesh's object-space position as
      // stored in the position pmap. The pmap is in the workbench's own
      // scaled space (about 1/27 of model units), which is what the kit's
      // pattern scale and offsets were tuned against -- so it is used as-is,
      // super-sampled with the game's 17 taps, rather than the mesh's own
      // positions.
      vec3 fvPatternMask = vec3(0.0);
      if (uHasPattern && uHasPos && uHasSurface) {
        vec4 fvNormalSrc = texture2D(uSurface, baseUV);
        vec2 fvPosCoord = vec2(baseUV.x, 1.0 - baseUV.y);
        vec4 fvPos = vec4(0.0);
        vec2 offsets[17];
        offsets[0] = vec2(-0.00107234, -0.00400203); offsets[1] = vec2(0.00195312, -0.00338291);
        offsets[2] = vec2(0.00400203, -0.00107234); offsets[3] = vec2(-0.000714896, -0.00266802);
        offsets[4] = vec2(0.000976565, -0.00169146); offsets[5] = vec2(0.00266802, -0.000714896);
        offsets[6] = vec2(-0.00338291, -0.00195312); offsets[7] = vec2(-0.00169146, -0.000976565);
        offsets[8] = vec2(0.0, 0.0); offsets[9] = vec2(0.00169146, 0.000976565);
        offsets[10] = vec2(0.00338291, 0.00195312); offsets[11] = vec2(-0.00266802, 0.000714896);
        offsets[12] = vec2(-0.000976565, 0.00169146); offsets[13] = vec2(0.000714896, 0.00266802);
        offsets[14] = vec2(-0.00400203, 0.00107234); offsets[15] = vec2(-0.00195312, 0.00338291);
        offsets[16] = vec2(0.00107234, 0.00400203);
        for (int k = 0; k < 17; k++) {
          fvPos += texture2D(uPos, fvPosCoord + offsets[k]) * 0.05882353;
        }
        // extract integer HDR values out from the RGBA vtf
        fvPos.rgb = fvPos.rgb * (fvPos.a * 16.0);
        vec3 fvNormal = normalize(fvNormalSrc.xyz * 2.0 - 1.0);
        vec3 fvTexX = texture2D(uPattern, xf(uPatternXf0, uPatternXf1, fvPos.yz)).rgb;
        vec3 fvTexY = texture2D(uPattern, xf(uPatternXf0, uPatternXf1, fvPos.xz)).rgb;
        vec3 fvTexZ = texture2D(uPattern, xf(uPatternXf0, uPatternXf1, fvPos.yx)).rgb;
        float yBlend = pow(abs(fvNormal.y), 7.0);
        float zBlend = pow(abs(fvNormal.z), 7.0);
        fvPatternMask = mix(mix(fvTexX, fvTexY, yBlend), fvTexZ, zBlend);
      } else if (uHasPattern) {
        // No pmap: fall back to the weapon's uvs.
        fvPatternMask = texture2D(uPattern, patternUV).rgb;
      }
      if (uStyle == 3) fvPatternMask *= fvPaintEdges;
      cPaint = mix(mix(mix(uColor0, uColor1, fvPatternMask.r), uColor2, fvPatternMask.g), uColor3, fvPatternMask.b);
      if (uStyle == 6) {
        cPaint = mix(cPaint, uColor2, fvMasks.g);
        cPaint = mix(cPaint, uColor3, fvMasks.b);
      }
    }
    if (uStyle == 4) {
      cPaint = uColor0;
    }
    if (uStyle == 4 || uStyle == 5 || uStyle == 6) {
      // chipped edges of anodized dye
      cPaint = mix(cPaint, vec3(0.05), flPaintEdges);
      cGrunge.rgb = mix(cGrunge.rgb, vec3(1.0), flPaintEdges);
      // anodize only in areas specified by the masks texture
      flPaintBlend = clamp(1.0 + flPaintBlend - fvMasks.r, 0.0, 1.0);
    }
    if (uStyle == 7) {
      cPaint = fvPattern.rgb;
    }
    float flPatinaBlend = 0.0;
    float flOilRubBlend = 1.0;
    if (uStyle == 8 || uStyle == 9) {
      flPatinaBlend = flPaintWear * flAo * flCavity * flCavity;
      flPatinaBlend = sstep(0.1, 0.2, flPatinaBlend * uWearAmt);
      flOilRubBlend = clamp(flCavity * flAo - uWearAmt * 0.1, 0.0, 1.0) - flGrunge;
      flOilRubBlend = sstep(0.0, 0.15, flOilRubBlend + 0.08);
      vec3 cPatina = mix(uColor1, uColor2, uWearAmt);
      vec3 cOilRubColor = mix(uColor1, uColor3, pow(uWearAmt, 0.5));
      cPatina = mix(cOilRubColor, cPatina, flOilRubBlend) * fvPattern.rgb;
      float fPatternLum = dot(fvPattern.rgb, vec3(0.3, 0.59, 0.11));
      vec3 cScratches = uColor0 * fPatternLum;
      cPatina = mix(cPatina, cScratches, flPatinaBlend);
      if (uStyle == 8) {
        cPaint = cPatina;
        flPaintBlend = 1.0 - fvMasks.r;
      } else {
        cPaint = mix(fvPattern.rgb, cPatina, fvMasks.r);
        flPaintBlend = flPaintBlend * (1.0 - fvMasks.r);
      }
    }

    // all paints
    vec3 cModulation = vec3(fvAoSrc.b);
    cPaint.rgb *= cGrunge.rgb;
    float flModulationLum = dot(cPaint.rgb, vec3(0.3, 0.59, 0.11));
    flModulationLum = 1.0 - sstep(0.08, 0.15, flModulationLum);
    if (uStyle == 1 || uStyle == 2 || uStyle == 3 || uStyle == 7) {
      flModulationLum *= 0.03;
      cModulation = cModulation * (cPaint.rgb + flModulationLum) * 0.5;
    } else if (uStyle == 9) {
      flModulationLum *= mix(0.03, 0.005, fvMasks.r);
      cModulation = cModulation * (cPaint.rgb + flModulationLum) * mix(0.5, 2.0, fvMasks.r);
    } else {
      flModulationLum *= 0.005;
      cModulation = cModulation * (cPaint.rgb + flModulationLum) * 2.0;
    }
    cPaint = clamp(cPaint + cModulation, 0.0, 1.0);
    cPaint.rgb *= flAo;
    outRgb = mix(cPaint, baseLinear, flPaintBlend);

    // specular intensity mask
    float flSpecMask;
    if (uStyle == 9) {
      flSpecMask = mix(uPaintIntensity, uPhongAlbedoFactor, fvMasks.r) * flAo * cGrunge.a;
    } else {
      flSpecMask = uPaintIntensity * flAo * cGrunge.a;
    }
    if (uStyle == 4 || uStyle == 5 || uStyle == 6 || uStyle == 8 || uStyle == 9) {
      if (uStyle == 8) {
        flSpecMask *= mix(flOilRubBlend * (1.0 - flPatinaBlend * uWearAmt), 1.0, flPatinaBlend);
      } else if (uStyle == 9) {
        float flPaintSpecBlend = sstep(0.9, 1.0, flPaintBlend) * fvMasks.r;
        flSpecMask *= mix(sstep(0.01, 0.0, flPaintBlend),
                          mix(flOilRubBlend * (1.0 - flPatinaBlend * uWearAmt), 1.0, flPatinaBlend), fvMasks.r);
        flSpecMask = mix(flSpecMask, cBase.a, flPaintSpecBlend);
        flPaintSpecBlend = sstep(0.9, 1.0, flPaintBlend) * (1.0 - fvMasks.r);
        outSpecMask = mix(flSpecMask, cBase.a, flPaintSpecBlend);
      } else {
        flSpecMask *= mix(uPaintIntensity, 1.0, flPaintEdges);
      }
      if (uStyle != 9) {
        outSpecMask = mix(flSpecMask * uPhongAlbedoFactor, cBase.a, flPaintBlend);
      }
    } else {
      float flPaintSpecBlend = sstep(0.9, 1.0, flPaintBlend);
      flSpecMask *= sstep(0.01, 0.0, flPaintBlend);
      outSpecMask = mix(flSpecMask, cBase.a, flPaintSpecBlend);
    }
  }

  float alpha = 1.0;
  if (uKeepAlpha) {
    // weapondecal: alpha is "semi-on/off" at 0.1; scrape cuts patches out.
    float n = noise(baseUV * 18.0) * 0.6 + noise(baseUV * 61.0) * 0.4;
    alpha = step(0.1, cBase.a) * sstep(uScrape - 0.04, uScrape + 0.04, n);
  }

  // Source's phong -> PBR. The game's specular colour per texel is
  //   specMask * lerp($phongboost, $phongalbedoboost * albedo, exp.g)
  // (phong_ps20b.fxc, vSpecularTint), so an albedo-tinted texel shines in
  // its own colour, boosted by a large factor (35 on the AK, 79 on an
  // antiqued finish): a dark blue patina throws a bright blue highlight,
  // on top of its ordinary diffuse. The surface sheet carries that as a
  // "metalness" whose F0 is the albedo's hue at the strength the boost
  // gives it; the drawn material is patched so the diffuse stays under it
  // and only the lights, not the room, see the tint (Source has no cubemap
  // on a composited weapon). The untinted remainder is a dielectric sheen
  // of the $phongboost strength.
  // The game's composite is an RGBA8 texture: the spec mask (its alpha)
  // saturates at 1, which matters when $phongalbedofactor is above 1.
  outSpecMask = clamp(outSpecMask, 0.0, 1.0);
  float tint = uAlbedoTint ? clamp(outExp.g, 0.0, 1.0) : 0.0;
  float maxc = max(outRgb.r, max(outRgb.g, outRgb.b));
  // Soft-clipped: Source's highlight overshoots 1 and its tone mapping
  // rolls it off; a hard clamp would turn every dark patina a flat white.
  float tinted = 1.0 - exp(-outSpecMask * uAlbedoBoost * maxc);
  // "metal" here is the strength of the albedo-tinted highlight; the drawn
  // material keeps the diffuse underneath it (see tintedPhongPatch).
  float metal = tint * tinted;
  if (uMode == 0) {
    gl_FragColor = vec4(outRgb, alpha);
  } else {
    // exponent (r * 255, Blinn-Phong) to GGX roughness; g = roughness,
    // b = metalness, a = specular intensity (dielectric part). Source adds
    // its phong on top of the diffuse; a PBR surface always has at least a
    // dielectric sheen, so the mask is boosted and floored rather than raw.
    float e = max(outExp.r * 255.0, 1.0);
    float rough = clamp(sqrt(2.0 / (e + 2.0)), 0.05, 1.0);
    float specular = clamp(0.2 + outSpecMask * uPhongBoost * 2.0, 0.2, 1.0);
    gl_FragColor = vec4(1.0, rough, metal, specular);
  }
}
`;

// ---------------------------------------------------------------------------
// A port of CS:GO's WeaponDecal shader (weapondecal_ps20b.fxc, first-person
// branch) for the sticker's own sheet. Everything that does not need the
// view direction is baked here; the holographic spectrum (DECALSTYLE 3)
// needs it, so that part runs in the live material (see holoShader below).
// ---------------------------------------------------------------------------
export const STICKER_FRAGMENT = /* glsl */ `
precision highp float;
varying vec2 vUv;

uniform sampler2D uBase;
uniform sampler2D uAo;        uniform bool uHasAo;
uniform sampler2D uScratches; uniform bool uHasScratches;
uniform sampler2D uGrunge;    uniform bool uHasGrunge;
uniform int uStyle;
uniform vec3 uTint, uTint2, uTint3, uTint4;  // linear
uniform float uTintLerpBase;                 // $desatbasetint
uniform float uWearAmt, uWearWidth, uWearRemapped, uUnWearStrength, uGrungeScale;
uniform vec4 uPatXf0, uPatXf1;
uniform float uAspect;
uniform float uRoughness, uMetalness, uSpecular;
uniform int uMode;   // 0 = colour + cut-out; 1 = surface (g rough, b metal, a spec);
                     // 2 = the paper backing, cut to the same outline (a sticker on its own)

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

// HLSL's smoothstep, which the original leans on with REVERSED edges
// (smoothstep(0.58, 0.56, x) as a falling ramp). GLSL leaves that undefined,
// so the formula is spelled out.
float sstep(float e0, float e1, float x) {
  float t = clamp((x - e0) / (e1 - e0), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

void main() {
  vec2 baseUV = vUv;
  vec2 patternUV = vec2(dot(baseUV, uPatXf0.xy) + uPatXf0.w, dot(baseUV, uPatXf1.xy) + uPatXf1.w);
  patternUV.y = (patternUV.y - 0.5) * uAspect + 0.5;

  vec4 cOut = texture2D(uBase, patternUV);
  cOut.rgb = toLinear(cOut.rgb);
  vec3 desat = vec3(0.299, 0.587, 0.114);
  if (uTintLerpBase > 0.0) {
    cOut.rgb = mix(vec3(dot(desat, cOut.rgb)), cOut.rgb, uTintLerpBase);
  }

  // alpha values above 0.1 locally decrease wear to retain important areas
  float flUnWearImportance = uUnWearStrength * (1.0 - cOut.a);
  // semi-on/off alpha
  cOut.a = step(0.1, cOut.a);

  if (uStyle != 2) {
    if (uTintLerpBase > 0.0) {
      cOut.rgb = mix(cOut.rgb * uTint, cOut.rgb, cOut.g * uTintLerpBase);
    } else {
      cOut.rgb *= uTint;
    }
  } else {
    // colour-replace logo
    cOut.rgb = mix(mix(mix(uTint, uTint2, cOut.r), uTint3, cOut.g), uTint4, cOut.b);
  }

  // scratches and grunge
  vec4 fvAOSrc = uHasAo ? texture2D(uAo, baseUV) : vec4(1.0);
  fvAOSrc.rgb = toLinear(fvAOSrc.rgb);   // the game binds the decal AO sRGB
  vec4 fvScratchesSrc = uHasScratches ? texture2D(uScratches, baseUV * 0.5) : vec4(0.5);
  vec4 fvGrungeSrc = uHasGrunge ? texture2D(uGrunge, patternUV * uGrungeScale) : vec4(1.0);
  fvGrungeSrc.rgb = toLinear(fvGrungeSrc.rgb);
  float cavity = 1.0 - fvAOSrc.r * fvAOSrc.g * fvScratchesSrc.g;
  // uniform grunge
  cOut.rgb = mix(cOut.rgb, cOut.rgb * fvGrungeSrc.rgb, uWearAmt * 0.7);
  float flLocalRemappedWear = uWearRemapped - flUnWearImportance;
  float alphaWearPoint = clamp(flLocalRemappedWear - uWearWidth, 0.0, 1.0);
  float scratchWidth = 0.02;
  if (uStyle == 4) {
    // foil embossed labels have hard wear edges
    cOut.a *= step(alphaWearPoint + scratchWidth, cavity);
  } else {
    cOut.a *= sstep(alphaWearPoint - scratchWidth, alphaWearPoint + scratchWidth, cavity);
  }
  if (uStyle == 1 || uStyle == 3) {
    // paper-backed: wear down colour to the white paper backing
    float colorWear = sstep(flLocalRemappedWear - scratchWidth, flLocalRemappedWear + scratchWidth, cavity);
    cOut.rgb = mix(fvGrungeSrc.rgb, cOut.rgb, colorWear);
  }
  float specWear = 1.0;
  if (uStyle != 4 && uStyle != 5) {
    // foil stickers don't lose their shine
    float specWearPoint = clamp(flLocalRemappedWear + uWearWidth, 0.0, 1.0);
    specWear = sstep(specWearPoint - scratchWidth, specWearPoint + scratchWidth, cavity);
  }

  if (uMode == 0) {
    gl_FragColor = cOut;
  } else if (uMode == 2) {
    gl_FragColor = vec4(fvGrungeSrc.rgb, cOut.a);
  } else {
    gl_FragColor = vec4(1.0, uRoughness, uMetalness, uSpecular * specWear);
  }
}
`;
