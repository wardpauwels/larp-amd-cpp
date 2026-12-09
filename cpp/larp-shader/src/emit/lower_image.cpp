// Lower: image loads, stores, atomics and samples (MIMG).
#include <algorithm>
#include <bit>
#include <functional>

#include "emit/lower.hpp"
#include "emit/state.hpp"

namespace larp::shader::emit::lower {

R<void> Lower::image(const Inst& inst, std::size_t b, std::size_t i) {
    const auto& im = std::get<gfx10::fields::Image>(inst.fields);
    if (im.tfe || im.lwe) return fail("an image access with tfe or lwe");
    const std::string_view name = inst.name();
    const std::uint8_t dmask = im.dmask == 0 ? std::uint8_t{1} : im.dmask;
    const bool a16 = im.a16, d16 = im.d16, unorm = im.unorm;
    const Site site{b, i};
    LTRY(guard, this->guard(b, i));
    const std::size_t c = cur;
    std::uint32_t kind;
    std::size_t coords;
    switch (im.dim) {
    case 0: kind = 1, coords = 1; break;
    case 1: kind = 2, coords = 2; break;
    case 2: kind = 4, coords = 3; break;
    case 3:
        if (name.starts_with("image_sample") || name.starts_with("image_gather") || name == "image_get_resinfo") {
            kind = 5, coords = 3;
            break;
        }
        return fail("an image dimension (cube loads or MSAA)");
    case 4: kind = 6, coords = 2; break;
    case 5: kind = 7, coords = 3; break;
    default: return fail("an image dimension (cube loads or MSAA)");
    }
    std::vector<std::uint8_t> regs;
    for (const Operand& a : im.addr) {
        if (a.kind == Operand::Kind::Vector) {
            for (std::uint8_t k = 0; k < a.dwords; ++k) regs.push_back(static_cast<std::uint8_t>(a.code + k));
        }
    }
    auto addr_u32 = [&](std::size_t reg_idx) -> R<V> {
        if (reg_idx >= regs.size()) return fail("an image address");
        auto v = inst.read(Reg::v(regs[reg_idx]));
        if (!v) return fail("an image address");
        return i32_of(*v);
    };
    auto addr_packed = [&](std::size_t base_reg, std::size_t k) -> R<V> {
        LTRY(xv, addr_u32(base_reg + (a16 ? k / 2 : k)));
        if (!a16) return xv;
        const std::size_t cc = cur;
        V sh = s.m.i32(static_cast<std::uint32_t>(16 * (k % 2)));
        V mask = s.m.i32(0xFFFF);
        xv = s.m.bin(cc, Bin::LShr, xv, sh);
        return s.m.bin(cc, Bin::And, xv, mask);
    };
    auto addr_val = [&](std::size_t k) { return addr_packed(0, k); };
    auto sit = descriptors.find({site, false});
    if (sit == descriptors.end()) return fail("an untracked image");
    const Source& src = *sit->second;
    const bool store = name.starts_with("image_store");
    const UsedResource* used = store ? nullptr : used_kind(src);
    const bool uav = store || (used && used->kind.kind == ResourceType::Kind::Uav);
    const std::pair<std::uint32_t, std::uint32_t> props{kind | (uav ? 0x1000u : 0u), 0x409};
    if (name.starts_with("image_atomic_")) {
        const std::string_view op = name.substr(13);
        std::uint32_t code;
        if (op == "add" || op == "sub") code = 0;
        else if (op == "and") code = 1;
        else if (op == "or") code = 2;
        else if (op == "xor") code = 3;
        else if (op == "smin") code = 4;
        else if (op == "smax") code = 5;
        else if (op == "umin") code = 6;
        else if (op == "umax") code = 7;
        else if (op == "swap") code = 8;
        else if (op == "cmpswap") code = UINT32_MAX;
        else return fail(name);
        if (d16 || a16) return fail("a 16-bit image atomic");
        const bool compare = code == UINT32_MAX;
        bool wide;
        if ((!compare && dmask == 1) || (compare && dmask == 3)) wide = false;
        else if ((!compare && dmask == 3) || (compare && dmask == 15)) wide = true;
        else return fail("an image atomic data mask");
        V iu = s.m.undef(s.t.i32);
        std::vector<V> cs(3, iu);
        for (std::size_t k = 0; k < coords && k < 3; ++k) {
            LTRY(a, addr_val(k));
            cs[k] = a;
        }
        if (im.data.kind != Operand::Kind::Vector) return fail("image atomic data");
        const std::uint8_t reg = im.data.code;
        const std::uint8_t width = wide ? 2 : 1;
        LTRY(vals, vgprs(inst, im.data, static_cast<std::uint8_t>(compare ? 2 * width : width)));
        Ty ty;
        std::uint32_t component;
        if (wide) {
            s.flags |= flags::INT64 | flags::ATOMIC_TYPED64 | flags::ATOMIC_HEAP64;
            ty = s.m.int_ty(64);
            component = 0x107;
        } else {
            ty = s.t.i32;
            component = 0x105;
        }
        V original = wide ? join64(vals[0], vals[1]) : vals[0];
        V value = original;
        if (op == "sub") {
            V zero = s.m.int_const(ty, 0);
            value = s.m.bin(c, Bin::Sub, zero, original);
        }
        LTRY(h, handle(site, src, false, {kind | 0x1000, component}));
        std::vector<V> args{h};
        std::string_view intrinsic;
        std::uint32_t opcode;
        if (compare) {
            V comparand = wide ? join64(vals[2], vals[3]) : vals[1];
            args.insert(args.end(), cs.begin(), cs.end());
            args.push_back(comparand);
            args.push_back(value);
            intrinsic = wide ? "atomicCompareExchange.i64" : "atomicCompareExchange.i32";
            opcode = 79;
        } else {
            args.push_back(s.m.i32(code));
            args.insert(args.end(), cs.begin(), cs.end());
            args.push_back(value);
            intrinsic = wide ? "atomicBinOp.i64" : "atomicBinOp.i32";
            opcode = 78;
        }
        auto at = begin_guarded(guard);
        V r = s.op(cur, intrinsic, Attr::NoUnwind, ty, opcode, args);
        if (im.cache.glc) {
            const std::array<std::pair<V, V>, 1> pv{{{r, original}}};
            V old = end_guarded(at, pv)[0];
            if (wide) {
                auto [lo, hi] = split64(old);
                write(inst, Reg::v(reg), lo, std::nullopt);
                write(inst, Reg::v(static_cast<std::uint8_t>(reg + 1)), hi, std::nullopt);
            } else {
                write(inst, Reg::v(reg), old, std::nullopt);
            }
        } else {
            end_guarded(at, {});
        }
        return {};
    }
    if (store) {
        if (name != "image_store") return fail("an image store to a mip level");
        if (dmask != 0xF) return fail("an image store of some channels");
        V iu = s.m.undef(s.t.i32);
        std::vector<V> cs(3, iu);
        for (std::size_t k = 0; k < coords && k < 3; ++k) {
            LTRY(a, addr_val(k));
            cs[k] = a;
        }
        if (im.data.kind != Operand::Kind::Vector) return fail("image store data");
        const std::uint8_t reg = im.data.code;
        std::vector<V> vals;
        for (std::uint8_t k = 0; k < 4; ++k) {
            const std::uint8_t r = d16 ? k / 2 : k;
            auto v = inst.read(Reg::v(static_cast<std::uint8_t>(reg + r)));
            if (!v) return fail("image store data");
            if (d16) {
                LTRY(x0, i32_of(*v));
                V xv = x0;
                if (k % 2 == 1) {
                    V k16 = s.m.i32(16);
                    xv = s.m.bin(cur, Bin::LShr, xv, k16);
                }
                Ty f32t = s.t.f32;
                vals.push_back(s.op(cur, "legacyF16ToF32", Attr::ReadNone, f32t, 131, std::array{xv}));
            } else {
                LTRY(fv, float_of(*v));
                vals.push_back(fv);
            }
        }
        LTRY(h, handle(site, src, false, props));
        auto at = begin_guarded(guard);
        std::vector<V> args{h};
        args.insert(args.end(), cs.begin(), cs.end());
        args.insert(args.end(), vals.begin(), vals.end());
        args.push_back(s.m.i8(0xF));
        Ty voidt = s.t.void_;
        s.op(cur, "textureStore.f32", Attr::NoUnwind, voidt, 67, args);
        end_guarded(at, {});
        return {};
    }
    const bool has_cl = name.ends_with("_cl");
    std::uint32_t op;
    bool sample;
    if (name == "image_sample" || name == "image_sample_o" || name == "image_sample_cl") op = 60, sample = true;
    else if (name == "image_sample_lz" || name == "image_sample_l" || name == "image_sample_lz_o") op = 62, sample = true;
    else if (name == "image_sample_b" || name == "image_sample_b_cl") op = 61, sample = true;
    else if (name == "image_sample_c_lz") op = 65, sample = true;
    else if (name == "image_sample_d" || name == "image_sample_d_cl") op = 63, sample = true;
    else if (name == "image_get_lod" && s.pixel) op = 81, sample = true;
    else if ((name == "image_sample_c" || name == "image_sample_c_cl") && s.pixel) op = 64, sample = true;
    else if (name == "image_gather4" || name == "image_gather4_lz" || name == "image_gather4_lz_o" || name == "image_gather4_l" ||
             name == "image_gather4_l_o")
        op = 73, sample = true;
    else if (name == "image_load" || name == "image_load_mip") op = 66, sample = false;
    else if (name == "image_get_resinfo") op = 72, sample = false;
    else return fail(name);
    if (op == 72) {
        LTRY(h, handle(site, src, false, props));
        V mip;
        if (uav) {
            mip = s.m.undef(s.t.i32);
        } else {
            LTRY(a, addr_val(0));
            mip = a;
        }
        Ty i32t = s.t.i32;
        Ty dims = s.m.named_struct("dx.types.Dimensions", std::vector<Ty>(4, i32t));
        V d = s.op(c, "getDimensions", Attr::ReadOnly, dims, 72, std::array{h, mip});
        V one = s.m.i32(1);
        std::array<bool, 4> present;
        if (kind == 1) present = {true, false, false, true};
        else if (kind == 2 || kind == 5 || kind == 6) present = {true, true, false, true};
        else present = {true, true, true, true};
        if (im.data.kind != Operand::Kind::Vector) return fail("an image result");
        const std::uint8_t reg = im.data.code;
        std::uint8_t k = 0;
        for (std::uint32_t ch = 0; ch < 4; ++ch) {
            if (!((dmask >> ch) & 1)) continue;
            V xv = ((ch == 3 && uav) || !present[ch]) ? one : s.m.extract(c, d, ch);
            write(inst, Reg::v(static_cast<std::uint8_t>(reg + k)), xv, guard);
            ++k;
        }
        return {};
    }
    if (uav && op != 66) return fail("sampling a UAV");
    LTRY(h, handle(site, src, false, props));
    V fu = s.m.undef(s.t.f32);
    V iu = s.m.undef(s.t.i32);
    std::optional<std::array<V, 4>> gathered;
    std::optional<V> chosen;
    std::vector<V> rs;
    if (sample) {
        auto ssit = descriptors.find({site, true});
        if (ssit == descriptors.end()) return fail("an untracked sampler");
        const Source& ss = *ssit->second;
        const bool cmp = op == 64 || op == 65;
        if (cmp && (a16 || std::popcount(dmask) != 1)) return fail("a comparison sample of 16-bit coordinates or several channels");
        const std::pair<std::uint32_t, std::uint32_t> sprops{14u | (cmp ? 0x8000u : 0u), 0};
        LTRY(chs, chosen_samplers(site, ss, sprops));
        std::vector<V> shs;
        if (chs) {
            chosen = chs->second;
            shs = chs->first;
        } else {
            LTRY(one, handle(site, ss, true, sprops));
            shs = {one};
        }
        V sh = shs[0];
        const bool offset_word = name.ends_with("_o");
        const std::size_t first = std::size_t{offset_word} + std::size_t{name.starts_with("image_sample_b")} + std::size_t{cmp};
        const std::size_t spatial = coords - std::size_t{kind == 6 || kind == 7};
        const std::size_t grads = kind == 5 ? 2 : spatial;
        const std::size_t deriv_regs = op == 63 ? (a16 ? (grads + 1) / 2 : grads) : 0;
        const std::size_t coord_base = first + 2 * deriv_regs;
        auto to_float = [&](V xv) -> V {
            if (a16) {
                Ty f = s.t.f32;
                return s.op(cur, "legacyF16ToF32", Attr::ReadNone, f, 131, std::array{xv});
            }
            return as_float(xv);
        };
        if (kind == 5 && (unorm || op == 81)) return fail("a cube sample with texel coordinates or a level query");
        auto make_coords = [&](const std::vector<V>& raw) -> std::vector<V> {
            std::vector<V> cs(4, fu);
            for (std::size_t k = 0; k < coords && k < 4; ++k) {
                V xv = raw[a16 ? k / 2 : k];
                if (a16) {
                    const std::size_t cc = cur;
                    V shv = s.m.i32(static_cast<std::uint32_t>(16 * (k % 2)));
                    V mask = s.m.i32(0xFFFF);
                    V t = s.m.bin(cc, Bin::LShr, xv, shv);
                    xv = s.m.bin(cc, Bin::And, t, mask);
                }
                cs[k] = to_float(xv);
            }
            if (kind == 5) {
                auto dir = cube_direction(cs[0], cs[1], cs[2]);
                std::ranges::copy(dir, cs.begin());
            }
            if (unorm) {
                Ty i32t = s.t.i32;
                Ty dims = s.m.named_struct("dx.types.Dimensions", std::vector<Ty>(4, i32t));
                V z = s.m.i32(0);
                V d = s.op(c, "getDimensions", Attr::ReadOnly, dims, 72, std::array{h, z});
                for (std::size_t k = 0; k < spatial && k < 4; ++k) {
                    V n = s.m.extract(c, d, static_cast<std::uint32_t>(k));
                    n = s.m.cast(c, Cast::UiToFp, n, s.t.f32);
                    cs[k] = s.m.bin(c, Bin::SDiv, cs[k], n);
                }
            }
            return cs;
        };
        const std::size_t coord_regs = a16 ? (coords + 1) / 2 : coords;
        std::vector<V> raw;
        for (std::size_t j = 0; j < coord_regs; ++j) {
            LTRY(a, addr_u32(coord_base + j));
            raw.push_back(a);
        }
        std::vector<V> cs = make_coords(raw);
        if (op == 81 && shs.size() > 1) return fail("a level query with a sampler chosen by control flow");
        if (op == 81) {
            if (im.data.kind != Operand::Kind::Vector) return fail("an image result");
            const std::uint8_t reg = im.data.code;
            for (std::size_t k = spatial; k < cs.size(); ++k) cs[k] = fu;
            Ty f32t = s.t.f32;
            std::uint8_t k = 0;
            for (std::uint32_t ch = 0; ch < 2; ++ch) {
                if (!((dmask >> ch) & 1)) continue;
                V clamped = s.m.boolean(ch == 0);
                V lod = s.op(c, "calculateLOD.f32", Attr::ReadOnly, f32t, 81, std::array{h, sh, cs[0], cs[1], cs[2], clamped});
                V xv = as_int(lod);
                write(inst, Reg::v(static_cast<std::uint8_t>(reg + k)), xv, guard);
                ++k;
            }
            return {};
        }
        const std::size_t offsets = kind == 5 ? 0 : std::min<std::size_t>(coords - std::size_t{kind == 6 || kind == 7}, 3);
        V zero = s.m.i32(0);
        std::vector<V> os(3, iu);
        for (std::size_t k = 0; k < offsets; ++k) os[k] = zero;
        if (offset_word && offsets > 0) {
            LTRY(w, addr_u32(0));
            std::optional<std::vector<std::int32_t>> folded;
            if (auto wv = s.m.int_value(w)) {
                const std::uint32_t wu = static_cast<std::uint32_t>(*wv);
                std::vector<std::int32_t> fields;
                bool ok = true;
                for (std::size_t k = 0; k < offsets; ++k) {
                    std::int32_t xq = static_cast<std::int32_t>((wu >> (8 * k)) & 0x3F);
                    if (xq >= 32) xq -= 64;
                    fields.push_back(xq);
                    if (xq < -8 || xq > 7) ok = false;
                }
                if (ok) folded = std::move(fields);
            }
            if (folded) {
                for (std::size_t k = 0; k < folded->size(); ++k) os[k] = s.m.i32(static_cast<std::uint32_t>((*folded)[k]));
            } else {
                const std::array<std::pair<std::size_t, std::uint32_t>, 3> at{{{0, 26}, {1, 18}, {2, 10}}};
                for (std::size_t q = 0; q < offsets; ++q) {
                    V left = s.m.i32(at[q].second);
                    V t = s.m.bin(c, Bin::Shl, w, left);
                    V k26 = s.m.i32(26);
                    os[at[q].first] = s.m.bin(c, Bin::AShr, t, k26);
                }
            }
        }
        std::vector<V> args{h, sh};
        args.insert(args.end(), cs.begin(), cs.end());
        V clamp = fu;
        if (has_cl) {
            LTRY(xv, addr_packed(coord_base, coords));
            clamp = to_float(xv);
        }
        auto read_bias = [&]() -> R<V> {
            LTRY(bias, addr_u32(std::size_t{offset_word}));
            if (a16) {
                V low = s.m.i32(0xFFFF);
                V bv = s.m.bin(c, Bin::And, bias, low);
                return to_float(bv);
            }
            return as_float(bias);
        };
        auto push_os = [&] { args.insert(args.end(), os.begin(), os.end()); };
        std::optional<std::pair<std::string_view, std::uint32_t>> call;
        if ((op == 60 || op == 61) && s.threads && !s.mesh) {
            LTRY_DO(cross_lane(false));
            std::optional<V> bias;
            if (op == 61) {
                LTRY(bv, read_bias());
                bias = bv;
            }
            std::array<std::vector<V>, 3> lanes;
            for (std::size_t j = 0; j < raw.size(); ++j) {
                if (coord_base + j >= regs.size()) return fail("an image address");
                auto v = inst.read(Reg::v(regs[coord_base + j]));
                if (!v) return fail("an image address");
                auto q = quad_lanes(*v, raw[j]);
                for (std::size_t l = 0; l < 3; ++l) lanes[l].push_back(q[l]);
            }
            std::vector<V> c0 = make_coords(lanes[0]);
            std::vector<V> c1 = make_coords(lanes[1]);
            std::vector<V> c2 = make_coords(lanes[2]);
            std::optional<V> scale;
            if (bias) scale = unary(21, *bias);
            std::vector<V> g(6, fu);
            const std::size_t n = kind == 5 ? 3 : spatial;
            for (std::size_t k = 0; k < n; ++k) {
                V dx = s.m.bin(c, Bin::Sub, c1[k], c0[k]);
                V dy = s.m.bin(c, Bin::Sub, c2[k], c0[k]);
                if (scale) {
                    dx = s.m.bin(c, Bin::Mul, dx, *scale);
                    dy = s.m.bin(c, Bin::Mul, dy, *scale);
                }
                g[k] = dx;
                g[3 + k] = dy;
            }
            push_os();
            args.insert(args.end(), g.begin(), g.end());
            args.push_back(clamp);
            call = std::pair{std::string_view{"sampleGrad.f32"}, 63u};
        } else if (op == 60 && !s.pixel) {
            push_os();
            args.push_back(s.m.f32(0));
            call = std::pair{std::string_view{"sampleLevel.f32"}, 62u};
        } else if (op == 60) {
            push_os();
            args.push_back(clamp);
            call = std::pair{std::string_view{"sample.f32"}, 60u};
        } else if (op == 61) {
            LTRY(bias, read_bias());
            push_os();
            if (s.pixel) {
                args.push_back(bias);
                args.push_back(clamp);
                call = std::pair{std::string_view{"sampleBias.f32"}, 61u};
            } else {
                args.push_back(bias);
                call = std::pair{std::string_view{"sampleLevel.f32"}, 62u};
            }
        } else if (op == 63 && kind == 5) {
            std::array<V, 2> len{fu, fu};
            for (std::size_t axis = 0; axis < 2; ++axis) {
                V sum = s.m.f32(0);
                for (std::size_t k = 0; k < 2; ++k) {
                    LTRY(x0, addr_packed(first + axis * deriv_regs, k));
                    V xv = to_float(x0);
                    V sq = s.m.bin(c, Bin::Mul, xv, xv);
                    sum = s.m.bin(c, Bin::Add, sum, sq);
                }
                len[axis] = unary(24, sum);
            }
            V longer = binary(35, len[0], len[1]);
            Ty i32t = s.t.i32;
            Ty dims = s.m.named_struct("dx.types.Dimensions", std::vector<Ty>(4, i32t));
            V z = s.m.i32(0);
            V d = s.op(c, "getDimensions", Attr::ReadOnly, dims, 72, std::array{h, z});
            V width = s.m.extract(c, d, 0);
            width = s.m.cast(c, Cast::UiToFp, width, s.t.f32);
            V texels = s.m.bin(c, Bin::Mul, longer, width);
            V lod = unary(23, texels);
            push_os();
            args.push_back(lod);
            call = std::pair{std::string_view{"sampleLevel.f32"}, 62u};
        } else if (op == 63) {
            std::vector<V> g(6, fu);
            for (std::size_t k = 0; k < spatial; ++k) {
                LTRY(xg, addr_packed(first, k));
                g[k] = to_float(xg);
                LTRY(yg, addr_packed(first + deriv_regs, k));
                g[3 + k] = to_float(yg);
            }
            push_os();
            args.insert(args.end(), g.begin(), g.end());
            args.push_back(clamp);
            call = std::pair{std::string_view{"sampleGrad.f32"}, 63u};
        } else if (op == 64 || op == 65) {
            LTRY(ref0, addr_u32(first - 1));
            V reference = as_float(ref0);
            push_os();
            args.push_back(reference);
            if (op == 64) {
                args.push_back(clamp);
                call = std::pair{std::string_view{"sampleCmp.f32"}, op};
            } else {
                call = std::pair{std::string_view{"sampleCmpLevelZero.f32"}, op};
            }
        } else if (op == 62) {
            V lod;
            if (name == "image_sample_l") {
                LTRY(xv, addr_packed(coord_base, coords));
                lod = to_float(xv);
            } else {
                lod = s.m.f32(0);
            }
            push_os();
            args.push_back(lod);
            call = std::pair{std::string_view{"sampleLevel.f32"}, 62u};
        } else {
            if (name == "image_gather4") return fail("a gather with implicit level");
            if (std::popcount(dmask) != 1) return fail("a gather of several channels");
            if ((name == "image_gather4_l" || name == "image_gather4_l_o") && coords == 2 && spatial == 2) {
                LTRY(lod0, addr_packed(coord_base, coords));
                V lod = to_float(lod0);
                Ty i32t = s.t.i32;
                Ty f32t = s.t.f32;
                V fzero = s.m.f32(0);
                lod = binary(35, lod, fzero);
                lod = unary(26, lod);
                V mip = s.m.cast(c, Cast::FpToUi, lod, i32t);
                Ty dims = s.m.named_struct("dx.types.Dimensions", std::vector<Ty>(4, i32t));
                V d = s.op(c, "getDimensions", Attr::ReadOnly, dims, 72, std::array{h, mip});
                V half = s.m.f32(std::bit_cast<std::uint32_t>(0.5f));
                V one = s.m.f32(std::bit_cast<std::uint32_t>(1.0f));
                std::array<V, 2> lo{iu, iu}, hi{iu, iu};
                for (std::size_t k = 0; k < 2; ++k) {
                    V n = s.m.extract(c, d, static_cast<std::uint32_t>(k));
                    n = s.m.cast(c, Cast::UiToFp, n, f32t);
                    V last = s.m.bin(c, Bin::Sub, n, one);
                    V t = s.m.bin(c, Bin::Mul, cs[k], n);
                    t = s.m.bin(c, Bin::Sub, t, half);
                    V firstv = unary(27, t);
                    V by = s.m.cast(c, Cast::SiToFp, os[k], f32t);
                    firstv = s.m.bin(c, Bin::Add, firstv, by);
                    V next = s.m.bin(c, Bin::Add, firstv, one);
                    for (auto [slot, xv] : {std::pair{&lo[k], firstv}, std::pair{&hi[k], next}}) {
                        V y = binary(35, xv, fzero);
                        y = binary(36, y, last);
                        *slot = s.m.cast(c, Cast::FpToSi, y, i32t);
                    }
                }
                const std::uint32_t ch = static_cast<std::uint32_t>(std::countr_zero(dmask));
                std::array<V, 4> g{fu, fu, fu, fu};
                const std::array<std::pair<V, V>, 4> texels{{{lo[0], hi[1]}, {hi[0], hi[1]}, {hi[0], lo[1]}, {lo[0], lo[1]}}};
                for (std::size_t q = 0; q < 4; ++q) {
                    V r = s.op(c, "textureLoad.f32", Attr::ReadOnly, s.t.res_ret, 66,
                               std::array{h, mip, texels[q].first, texels[q].second, iu, iu, iu, iu});
                    g[q] = s.m.extract(c, r, ch);
                }
                gathered = g;
            } else {
                args.push_back(os[0]);
                args.push_back(os[1]);
                args.push_back(s.m.i32(static_cast<std::uint32_t>(std::countr_zero(dmask))));
                call = std::pair{std::string_view{"textureGather.f32"}, 73u};
            }
        }
        if (call) {
            for (V shv : shs) {
                args[1] = shv;
                rs.push_back(s.op(c, call->first, Attr::ReadOnly, s.t.res_ret, call->second, args));
            }
        }
    } else {
        std::vector<V> cs(3, iu);
        for (std::size_t k = 0; k < coords && k < 3; ++k) {
            LTRY(a, addr_val(k));
            cs[k] = a;
        }
        V mip;
        if (name == "image_load_mip") {
            LTRY(a, addr_val(coords));
            mip = a;
        } else if (uav) {
            s.flags |= flags::TYPED_UAV_LOADS;
            mip = iu;
        } else {
            mip = s.m.i32(0);
        }
        std::vector<V> args{h, mip};
        args.insert(args.end(), cs.begin(), cs.end());
        args.insert(args.end(), {iu, iu, iu});
        rs.push_back(s.op(c, "textureLoad.f32", Attr::ReadOnly, s.t.res_ret, 66, args));
    }
    if (im.data.kind != Operand::Kind::Vector) return fail("an image result");
    const std::uint8_t reg = im.data.code;
    std::vector<std::uint32_t> channels;
    for (std::uint32_t ch = 0; ch < 4; ++ch) {
        if (op == 73 || ((dmask >> ch) & 1)) channels.push_back(ch);
    }
    std::vector<V> xs;
    for (std::uint32_t ch : channels) {
        V xv;
        if (gathered) {
            xv = (*gathered)[ch];
        } else {
            if (rs.empty()) return fail("an image access without a result");
            xv = s.m.extract(c, rs.back(), ch);
            if (chosen) {
                for (std::size_t k = rs.size() - 1; k-- > 0;) {
                    V y = s.m.extract(c, rs[k], ch);
                    V kv = s.m.i32(static_cast<std::uint32_t>(k));
                    V eq = s.m.cmp(c, pred::EQ, *chosen, kv);
                    xv = s.m.select(c, eq, y, xv);
                }
            }
        }
        xs.push_back(d16 ? f16_bits(xv, false) : as_int(xv));
    }
    if (d16) {
        V k16 = s.m.i32(16);
        std::vector<V> packed;
        for (std::size_t q = 0; q < xs.size(); q += 2) {
            if (q + 1 < xs.size()) {
                V hi = s.m.bin(c, Bin::Shl, xs[q + 1], k16);
                packed.push_back(s.m.bin(c, Bin::Or, xs[q], hi));
            } else {
                packed.push_back(xs[q]);
            }
        }
        xs = std::move(packed);
    }
    for (std::size_t k = 0; k < xs.size(); ++k) write(inst, Reg::v(static_cast<std::uint8_t>(reg + k)), xs[k], guard);
    return {};
}

std::array<V, 3> Lower::cube_direction(V sv, V t, V face) {
    const std::size_t c = cur;
    auto k = [&](float v) { return s.m.f32(std::bit_cast<std::uint32_t>(v)); };
    V two = k(2.0f);
    V three = k(3.0f);
    V u = s.m.bin(c, Bin::Mul, sv, two);
    u = s.m.bin(c, Bin::Sub, u, three);
    V v = s.m.bin(c, Bin::Mul, t, two);
    v = s.m.bin(c, Bin::Sub, v, three);
    V z = s.m.f32(0x80000000u);
    V nu = s.m.bin(c, Bin::Sub, z, u);
    V nv = s.m.bin(c, Bin::Sub, z, v);
    V one = k(1.0f);
    V mone = k(-1.0f);
    V f = s.m.cast(c, Cast::FpToUi, face, s.t.i32);
    const std::array<std::array<V, 6>, 3> table{{
        {one, mone, u, u, u, nu},
        {nv, nv, one, mone, nv, nv},
        {nu, u, v, nv, one, mone},
    }};
    std::array<V, 3> out;
    for (std::size_t row = 0; row < 3; ++row) {
        V r = table[row][0];
        for (std::size_t n = 1; n < 6; ++n) {
            V kn = s.m.i32(static_cast<std::uint32_t>(n));
            V eq = s.m.cmp(c, pred::EQ, f, kn);
            r = s.m.select(c, eq, table[row][n], r);
        }
        out[row] = r;
    }
    return out;
}

V Lower::buffer_atomic(std::uint32_t op, V h, std::array<V, 3> coords, std::span<const V> vals) {
    Ty i32t = s.t.i32;
    if (op == UINT32_MAX) {
        std::vector<V> args{h};
        args.insert(args.end(), coords.begin(), coords.end());
        args.push_back(vals[1]);
        args.push_back(vals[0]);
        return s.op(cur, "atomicCompareExchange.i32", Attr::NoUnwind, i32t, 79, args);
    }
    std::vector<V> args{h, s.m.i32(op)};
    args.insert(args.end(), coords.begin(), coords.end());
    args.push_back(vals[0]);
    return s.op(cur, "atomicBinOp.i32", Attr::NoUnwind, i32t, 78, args);
}

}  // namespace larp::shader::emit::lower
