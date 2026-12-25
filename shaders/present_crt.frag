#version 450

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D u_tex;

layout(push_constant) uniform PresentPush {
    float crt_enabled;
    float crt_mode; // 0 = High-Res PC/VGA, 1 = 480p EDTV / Sony BVM
    float scanline_strength;
    float mask_strength;
    float curvature;
    float vignette;
    float brightness;
    float halation;
    float convergence;
    float scanline_lines; // 0 = Auto (VGA high-res or 480p BVM), else explicit line count
    float src_width;
    float src_height;
    float dst_width;
    float dst_height;
} u;

vec3 to_linear(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

vec3 to_srgb(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2));
}

vec2 apply_curvature(vec2 uv, float k) {
    vec2 c = uv * 2.0 - 1.0;
    vec2 offset = abs(c.yx) / vec2(4.5, 4.5);
    c = c + c * offset * offset * (k * 7.5);
    return c * 0.5 + 0.5;
}

// Smooth anti-aliased glass edge mask (avoids jagged curved corners)
float glass_edge_mask(vec2 uv, float k) {
    vec2 d = min(uv, 1.0 - uv);
    float px = 1.5 / max(min(u.dst_width, u.dst_height), 1.0);
    float edge = smoothstep(0.0, px, d.x) * smoothstep(0.0, px, d.y);
    if (k > 0.001) {
        vec2 c = abs(uv * 2.0 - 1.0);
        float r = clamp(k * 0.35, 0.005, 0.08);
        vec2 q = max(c - (1.0 - r), vec2(0.0));
        float corner = 1.0 - smoothstep(r - px * 2.0, r, length(q));
        edge *= corner;
    }
    return edge;
}

// High-res VGA CRT sampling with subtle radial RGB gun convergence
vec3 sample_vga_linear(vec2 uv) {
    if (u.convergence <= 0.001) {
        return to_linear(texture(u_tex, uv).rgb);
    }
    vec2 centered = uv * 2.0 - 1.0;
    float radial = 0.25 + 0.75 * dot(centered, centered);
    // Sub-pixel shift scaled to output resolution so it stays crisp at 1440p/4K
    vec2 shift = vec2(u.convergence * 0.65 * radial / max(u.dst_width, 320.0),
                      u.convergence * 0.25 * radial * centered.y / max(u.dst_height, 240.0));
    float r = texture(u_tex, clamp(uv + shift, vec2(0.0), vec2(1.0))).r;
    float g = texture(u_tex, uv).g;
    float b = texture(u_tex, clamp(uv - shift, vec2(0.0), vec2(1.0))).b;
    return to_linear(vec3(r, g, b));
}

// Linear-light phosphor halation / bloom (resolution-independent radius)
vec3 sample_halation(vec2 uv) {
    float aspect = max(u.dst_width, 1.0) / max(u.dst_height, 1.0);
    vec2 r1 = vec2(0.0028 / aspect, 0.0028);
    vec2 r2 = vec2(0.0065 / aspect, 0.0065);

    vec3 acc = vec3(0.0);
    acc += to_linear(texture(u_tex, clamp(uv + vec2( r1.x, 0.0), 0.0, 1.0)).rgb) * 0.16;
    acc += to_linear(texture(u_tex, clamp(uv + vec2(-r1.x, 0.0), 0.0, 1.0)).rgb) * 0.16;
    acc += to_linear(texture(u_tex, clamp(uv + vec2(0.0,  r1.y), 0.0, 1.0)).rgb) * 0.16;
    acc += to_linear(texture(u_tex, clamp(uv + vec2(0.0, -r1.y), 0.0, 1.0)).rgb) * 0.16;
    acc += to_linear(texture(u_tex, clamp(uv + vec2( r2.x,  r2.y), 0.0, 1.0)).rgb) * 0.09;
    acc += to_linear(texture(u_tex, clamp(uv + vec2(-r2.x,  r2.y), 0.0, 1.0)).rgb) * 0.09;
    acc += to_linear(texture(u_tex, clamp(uv + vec2( r2.x, -r2.y), 0.0, 1.0)).rgb) * 0.09;
    acc += to_linear(texture(u_tex, clamp(uv + vec2(-r2.x, -r2.y), 0.0, 1.0)).rgb) * 0.09;
    // Emphasize bright phosphor highlights (neon rails, boost glow, headlights)
    float luma = dot(acc, vec3(0.2126, 0.7152, 0.0722));
    float knee = smoothstep(0.18, 0.85, luma);
    return acc * (0.35 + 0.65 * knee);
}

void main() {
    vec2 uv = v_uv;
    if (u.crt_enabled <= 0.5) {
        out_color = vec4(texture(u_tex, uv).rgb, 1.0);
        return;
    }

    if (u.curvature > 0.001) {
        uv = apply_curvature(uv, u.curvature);
    }

    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        out_color = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    // 1. Crisp high-res sample in linear light + subtle RGB convergence
    vec3 col = sample_vga_linear(uv);

    // 2. Phosphor halation / bloom in linear light
    if (u.halation > 0.001) {
        vec3 halo = sample_halation(uv);
        col += halo * (u.halation * 0.45);
    }

    float luma = clamp(dot(col, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.5);

    // 3. Scanlines over full supersampled high-res 3D
    if (u.scanline_strength > 0.001) {
        float dst_h = max(u.dst_height, 240.0);
        if (u.crt_mode > 0.5) {
            // 480p EDTV / Sony BVM mode: distinct 480-line Gaussian electron beam
            // laid over the full supersampled high-res image, with per-channel beam bloom.
            float lines = (u.scanline_lines > 1.0) ? u.scanline_lines : 480.0;
            float px_per_line = dst_h / max(lines, 1.0);
            // Keep 480p scanlines crisp at 1080p (2.25 px/line), 1440p (3.0), and 4K (4.5),
            // rolling off cleanly only when approaching the Nyquist floor.
            float nyquist_fade = smoothstep(1.45, 2.15, px_per_line);

            float d = fract(uv.y * lines) - 0.5; // 0 at scanline center, +-0.5 in dark gap
            vec3 chan_luma = clamp(col, vec3(0.0), vec3(1.0));
            // Tight beam in shadows for distinct BVM black gaps; widens per RGB channel on highlights.
            float aa_widen = (2.5 - clamp(px_per_line, 1.5, 2.5)) * 0.05;
            vec3 sigma = mix(vec3(0.23), vec3(0.42), chan_luma) + vec3(aa_widen);
            vec3 beam = exp(-(d * d) / (2.0 * sigma * sigma));

            float depth = clamp(u.scanline_strength, 0.0, 1.0) * nyquist_fade;
            vec3 scan_gain = mix(vec3(1.0), beam, depth);
            // Energy compensation keeps midtones punchy while preserving dark inter-line gaps.
            col *= scan_gain * (1.0 + depth * 0.42);
        } else {
            // High-res PC/VGA mode: subtle, decoupled, Nyquist-safe cosine scanlines
            float lines = (u.scanline_lines > 1.0)
                              ? u.scanline_lines
                              : clamp(floor(dst_h / 3.0), 240.0, 720.0);
            float px_per_line = dst_h / max(lines, 1.0);
            float nyquist_fade = smoothstep(1.8, 2.75, px_per_line);

            float phase = uv.y * lines * 6.2831853;
            float wave = 0.5 - 0.5 * cos(phase); // 0 at scanline center, 1 in inter-line gap
            float beam_bloom = mix(1.0, 0.45, clamp(luma, 0.0, 1.0));
            float depth = u.scanline_strength * 0.62 * nyquist_fade * beam_bloom;
            float scan_gain = mix(1.0, 1.0 - depth, wave);
            col *= scan_gain * (1.0 + depth * 0.28);
        }
    }

    // 4. Resolution-aware Trinitron aperture-grille phosphor mask
    if (u.mask_strength > 0.001) {
        // Use 3px triad on 1080p/1440p, 6px triad (2px per phosphor) on 4K+ so mask stays crisp
        float triad = (u.dst_height >= 1800.0) ? 6.0 : 3.0;
        float sub = mod(gl_FragCoord.x, triad) / (triad / 3.0);
        vec3 grille = vec3(
            (sub < 1.0) ? 1.12 : 0.72,
            (sub >= 1.0 && sub < 2.0) ? 1.12 : 0.72,
            (sub >= 2.0) ? 1.12 : 0.72
        );
        // Real phosphors bloom slightly across grille wires at peak brightness
        float mask_amt = u.mask_strength * mix(1.0, 0.65, clamp(luma * 0.7, 0.0, 1.0));
        col *= mix(vec3(1.0), grille, mask_amt);
    }

    // 5. Gentle glass vignette, brightness, and rounded bezel edge
    if (u.vignette > 0.001) {
        vec2 vig_uv = uv * (1.0 - uv);
        float vig = clamp(pow(vig_uv.x * vig_uv.y * 16.0, 0.22), 0.0, 1.0);
        col *= mix(1.0, vig, u.vignette);
    }

    col *= u.brightness;
    col *= glass_edge_mask(uv, u.curvature);

    out_color = vec4(to_srgb(col), 1.0);
}
