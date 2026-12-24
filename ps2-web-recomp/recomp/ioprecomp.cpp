// ioprecomp <folder with .IRX modules> <out dir>: translates the I/O processor's modules to C++
// (iop_<name>.cpp and iop_table.cpp with register_generated_iop()). An empty or missing folder makes an
// empty table: the runtime then interprets the modules.
//
// A module is loaded wherever there is room, so the code is written relative to a base, and every
// immediate the loader changes is read from memory once the module is there (bind()). Code is translated
// block by block from where it can be entered: the module's entry, branch and call targets, returns, and
// every address in it that the relocations mention (tables of functions, handlers handed to the kernel).
#include "ps2/iop_code.hpp"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

using u32 = std::uint32_t;

struct Module {
    std::string name;
    std::vector<u32> text;           // the words of the code, as if loaded at 0
    std::map<u32, u32> changed;      // offset -> ps2::iop::Changed
    std::set<u32> skipped;           // import and export tables: not code of the module's own
    std::set<u32> starts;            // where a block starts
    std::set<u32> functions;         // where a piece starts
    std::set<u32> done, given_up;
};

u32 get32(const std::vector<std::uint8_t> &d, std::size_t at) {
    u32 v = 0;
    if (at + 4 <= d.size()) std::memcpy(&v, d.data() + at, 4);
    return v;
}
u32 get16(const std::vector<std::uint8_t> &d, std::size_t at) { return at + 2 <= d.size() ? static_cast<u32>(d[at] | d[at + 1] << 8) : 0u; }

std::int32_t simm(u32 w) { return static_cast<std::int16_t>(w & 0xFFFFu); }

enum class Kind { Plain, Branch, Jump, Call, JumpRegister, CallRegister, Other };

Kind kind_of(u32 w) {
    const u32 op = w >> 26, fn = w & 63u, rs = w >> 21 & 31u, rt = w >> 16 & 31u;
    switch (op) {
    case 0:
        switch (fn) {
        case 0x00: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07: case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: case 0x18: case 0x19: case 0x1A: case 0x1B:
        case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27: case 0x2A: case 0x2B: return Kind::Plain;
        case 0x08: return Kind::JumpRegister;
        case 0x09: return Kind::CallRegister;
        default: return Kind::Other;
        }
    case 1: return (rt & 0x0Eu) == 0 ? Kind::Branch : Kind::Other;
    case 2: return Kind::Jump;
    case 3: return Kind::Call;
    case 4: case 5: case 6: case 7: return Kind::Branch;
    case 8: case 9: case 10: case 11: case 12: case 13: case 14: case 15: return Kind::Plain;
    case 16: return rs == 0 || rs == 4 || (w & 0x0200003Fu) == 0x02000010u ? Kind::Plain : Kind::Other;
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2E: case 0x2F: return Kind::Plain;
    default: return Kind::Other;
    }
}

u32 branch_target(u32 at, u32 w) { return at + 4 + (static_cast<u32>(simm(w)) << 2); }

bool load(const fs::path &file, Module &m) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<std::uint8_t> d((std::istreambuf_iterator<char>(in)), {});
    if (d.size() < 52 || std::memcmp(d.data(), "\x7f" "ELF", 4) != 0) return false;
    u32 iopmod = 0, load_off = 0, load_size = 0, mem_size = 0;
    for (u32 i = 0; i < get16(d, 44); ++i) {
        const std::size_t ph = get32(d, 28) + i * get16(d, 42);
        if (get32(d, ph) == 0x70000080u) iopmod = get32(d, ph + 4);
        if (get32(d, ph) == 1 && !load_size) load_off = get32(d, ph + 4), load_size = get32(d, ph + 16), mem_size = get32(d, ph + 20);
    }
    if (!iopmod || !load_size || load_off + load_size > d.size()) return false;
    const u32 text_size = std::min(get32(d, iopmod + 12), load_size) & ~3u, entry = get32(d, iopmod + 4);
    const bool v2 = get16(d, 16) == 0xFF81u;
    std::vector<u32> memory((std::max(mem_size, load_size) + 3) / 4);
    std::memcpy(memory.data(), d.data() + load_off, load_size);

    // The relocations, as the loader does them (runtime/src/iop/kernel.cpp relocate()) with the base 0.
    std::set<u32> mentioned;
    const auto word = [&](u32 at) -> u32 & {
        static u32 none;
        return at / 4 < memory.size() ? memory[at / 4] : none = 0;
    };
    const auto note = [&](u32 at, u32 how) {
        if (at < text_size) m.changed[at] = how;
    };
    for (u32 i = 0; i < get16(d, 48); ++i) {
        const std::size_t sh = get32(d, 32) + i * get16(d, 46);
        if (get32(d, sh + 4) != 9) continue;
        const u32 off = get32(d, sh + 16), count = get32(d, sh + 20) / 8;
        u32 high = 0;
        for (u32 k = 0; k < count; ++k) {
            const u32 at = get32(d, off + k * 8), type = get32(d, off + k * 8 + 4) & 0xFFu, insn = word(at);
            if (type == 2) note(at, ps2::iop::kAllChanged), mentioned.insert(insn);
            else if (type == 4) note(at, ps2::iop::kTargetChanged), mentioned.insert((insn & 0x03FFFFFFu) << 2);
            else if (type == 5) {
                note(at, ps2::iop::kHalfChanged);
                high = insn << 16;
                if (v2 && k + 1 < count) mentioned.insert(high + static_cast<u32>(simm(word(get32(d, off + (k + 1) * 8)))));
            } else if (type == 6) {
                note(at, ps2::iop::kHalfChanged);
                mentioned.insert(high + static_cast<u32>(simm(insn)));
            }
        }
    }
    m.text.assign(memory.begin(), memory.begin() + text_size / 4);

    // Import tables (their stubs are written by the loader) and export tables.
    for (u32 at = 0; at + 20 <= text_size; at += 4) {
        if (m.text[at / 4] == 0x41E00000u) {
            u32 end = at + 20;
            while (end + 8 <= text_size && m.text[end / 4] == 0x03E00008u && (m.text[end / 4 + 1] & 0xFFFF0000u) == 0x24000000u) end += 8;
            for (u32 a = at; a < end; a += 4) m.skipped.insert(a), m.changed[a] = ps2::iop::kAllChanged;
        } else if (m.text[at / 4] == 0x41C00000u) {
            u32 end = at + 20;
            while (end < text_size && m.text[end / 4]) end += 4;
            for (u32 a = at; a < end; a += 4) m.skipped.insert(a);
        }
    }

    std::deque<u32> todo;
    const auto start = [&](u32 at, bool function) {
        if ((at & 3u) || at >= text_size || m.skipped.count(at)) return;
        if (function) m.functions.insert(at);
        if (m.starts.insert(at).second) todo.push_back(at);
    };
    start(entry, true);
    for (const u32 at : mentioned) start(at, true);
    while (!todo.empty()) {
        u32 at = todo.front();
        todo.pop_front();
        for (;; at += 4) {
            if (at >= text_size || m.skipped.count(at) || m.done.count(at)) break;
            const u32 w = m.text[at / 4];
            const Kind k = kind_of(w);
            if (k == Kind::Other) {
                m.given_up.insert(at);
                start(at + 4, false);
                break;
            }
            m.done.insert(at);
            if (k == Kind::Plain) continue;
            if (at + 4 >= text_size || kind_of(m.text[at / 4 + 1]) != Kind::Plain) {
                m.done.erase(at);
                m.given_up.insert(at);
                break;
            }
            if (k == Kind::Branch) start(branch_target(at, w), false), start(at + 8, false);
            if (k == Kind::Jump) start((w & 0x03FFFFFFu) << 2, false);
            if (k == Kind::Call) start((w & 0x03FFFFFFu) << 2, true), start(at + 8, false);
            if (k == Kind::CallRegister) start(at + 8, false);
            break;
        }
    }
    for (const u32 at : m.given_up) m.starts.erase(at);
    return true;
}

class Writer {
public:
    Writer(const Module &m, const std::string &id) : m_(m), id_(id) {}

    std::string module() {
        std::string pieces, entries;
        std::vector<u32> functions(m_.functions.begin(), m_.functions.end());
        if (functions.empty() || (!m_.starts.empty() && functions.front() > *m_.starts.begin())) functions.insert(functions.begin(), *m_.starts.begin());
        for (std::size_t i = 0; i < functions.size(); ++i) {
            from_ = functions[i];
            to_ = i + 1 < functions.size() ? functions[i + 1] : static_cast<u32>(m_.text.size() * 4);
            const std::string name = std::format("f_{:05X}", from_);
            std::string cases, blocks;
            for (auto s = m_.starts.lower_bound(from_); s != m_.starts.end() && *s < to_; ++s) {
                cases += std::format("    case 0x{0:X}u: goto L_{0:05X};\n", *s);
                entries += std::format("    {{0x{:X}u, {}}},\n", *s, name);
                blocks += block(*s);
            }
            if (cases.empty()) continue;
            pieces += std::format("void {}(Cpu &c, std::int64_t &budget) {{\n    std::uint32_t *const r = c.r;\n    switch (c.pc - B) {{\n{}    default: return;\n    }}\n{}}}\n\n", name, cases, blocks);
        }
        std::string changed;
        std::uint64_t hash = ps2::iop::kCodeHashStart;
        for (u32 at = 0; at < m_.text.size() * 4; at += 4) {
            u32 w = m_.text[at / 4];
            if (const auto c = m_.changed.find(at); c != m_.changed.end()) {
                changed += std::format("0x{:X}u,{}", at | c->second, ++columns_ % 12 ? " " : "\n    ");
                w = ps2::iop::code_word(w, c->second);
            }
            hash = ps2::iop::code_hash(hash, w);
        }
        if (changed.empty()) changed = "0u";
        std::string bind;
        for (std::size_t k = 0; k < constants_.size(); ++k) bind += std::format("    I[{}] = immediate(base + 0x{:X}u);\n", k, constants_[k]);
        return std::format("// {0}: translated by ioprecomp.\n#include \"ps2/iop_code.hpp\"\n\nnamespace gen_iop {{\nnamespace {{\n\nusing namespace ps2::iop;\n\nstd::uint32_t B;   // where it is loaded\nstd::uint32_t I[{1}];   // the constants the loader wrote into the code\n\n"
                           "inline std::uint32_t immediate(std::uint32_t at) {{\n    const std::uint32_t w = load32(at), op = w >> 26;\n    return op == 15 ? w << 16 : op >= 12 && op <= 14 ? w & 0xFFFFu : static_cast<std::uint32_t>(static_cast<std::int16_t>(w));\n}}\n"
                           "inline bool over(std::int64_t budget) {{ return budget <= 0 || kernel::switch_pending(); }}\ninline void leave(Cpu &c, std::uint32_t pc) {{ c.pc = pc, c.npc = pc + 4; }}\n\n"
                           "{2}void bind([[maybe_unused]] std::uint32_t base) {{\n    B = base;\n{3}}}\n\nconst std::uint32_t kChanged[] = {{\n    {4}\n}};\n\nconst CodeEntry kEntries[] = {{\n{5}}};\n\n}}\n\n"
                           "extern const CodeModule k_{6};\nconst CodeModule k_{6}{{\"{0}\", 0x{7:X}u, 0x{8:016X}ull, kChanged, {9}u, kEntries, {10}u, bind}};\n\n}}\n",
                           m_.name, std::max<std::size_t>(constants_.size(), 1), pieces, bind, changed, entries, id_, m_.text.size() * 4, hash, m_.changed.size(), m_.starts.size());
    }

private:
    const Module &m_;
    std::string id_;
    std::vector<u32> constants_;
    u32 from_ = 0, to_ = 0;
    std::size_t columns_ = 0;

    static std::string reg(u32 n) { return n ? std::format("r[{}]", n) : "0u"; }
    std::string constant(u32 at, u32 w) {
        if (m_.changed.count(at)) {
            constants_.push_back(at);
            return std::format("I[{}]", constants_.size() - 1);
        }
        const u32 op = w >> 26;
        return std::format("0x{:X}u", op == 15 ? w << 16 : op >= 12 && op <= 14 ? w & 0xFFFFu : static_cast<u32>(simm(w)));
    }

    std::string plain(u32 at) {
        const u32 w = m_.text[at / 4], op = w >> 26, rs = w >> 21 & 31u, rt = w >> 16 & 31u, rd = w >> 11 & 31u, sa = w >> 6 & 31u;
        const std::string s = reg(rs), t = reg(rt);
        const auto to = [](u32 n, const std::string &value) { return n ? std::format("r[{}] = {};", n, value) : std::string(); };
        const auto read = [](u32 n, const std::string &value) { return n ? std::format("r[{}] = {};", n, value) : std::format("(void)({});", value); };  // (a load may be a device's register: always done)
        const auto sign = [](const std::string &v) { return "static_cast<std::int32_t>(" + v + ")"; };
        if (op == 0) {
            switch (w & 63u) {
            case 0x00: return w ? to(rd, std::format("{} << {}", t, sa)) : "";
            case 0x02: return to(rd, std::format("{} >> {}", t, sa));
            case 0x03: return to(rd, std::format("static_cast<std::uint32_t>({} >> {})", sign(t), sa));
            case 0x04: return to(rd, std::format("{} << ({} & 31u)", t, s));
            case 0x06: return to(rd, std::format("{} >> ({} & 31u)", t, s));
            case 0x07: return to(rd, std::format("static_cast<std::uint32_t>({} >> ({} & 31u))", sign(t), s));
            case 0x0F: return "";
            case 0x10: return to(rd, "c.hi");
            case 0x11: return "c.hi = " + s + ";";
            case 0x12: return to(rd, "c.lo");
            case 0x13: return "c.lo = " + s + ";";
            case 0x18: return std::format("multiply(c, {}, {});", s, t);
            case 0x19: return std::format("multiply_unsigned(c, {}, {});", s, t);
            case 0x1A: return std::format("divide(c, {}, {});", s, t);
            case 0x1B: return std::format("divide_unsigned(c, {}, {});", s, t);
            case 0x20: case 0x21: return to(rd, rt ? s + " + " + t : s);
            case 0x22: case 0x23: return to(rd, s + " - " + t);
            case 0x24: return to(rd, s + " & " + t);
            case 0x25: return to(rd, rt ? s + " | " + t : s);
            case 0x26: return to(rd, s + " ^ " + t);
            case 0x27: return to(rd, "~(" + s + " | " + t + ")");
            case 0x2A: return to(rd, sign(s) + " < " + sign(t) + " ? 1u : 0u");
            case 0x2B: return to(rd, s + " < " + t + " ? 1u : 0u");
            }
        }
        if (op == 16) {
            if (rs == 0) return to(rt, rd == 12 ? "c.status" : rd == 13 ? "c.cause" : rd == 14 ? "c.epc" : rd == 15 ? "0x1Fu" : "0u");
            if (rs == 4) return rd == 12 ? "c.status = " + t + ";" : rd == 13 ? "c.cause = " + t + ";" : rd == 14 ? "c.epc = " + t + ";" : "";
            return "c.status = (c.status & ~0xFu) | ((c.status >> 2) & 0xFu);";
        }
        const std::string k = constant(at, w), a = rs ? s + " + " + k : k;
        switch (op) {
        case 8: case 9: return to(rt, a);
        case 10: return to(rt, sign(s) + " < " + sign(k) + " ? 1u : 0u");
        case 11: return to(rt, s + " < " + k + " ? 1u : 0u");
        case 12: return to(rt, s + " & " + k);
        case 13: return to(rt, s + " | " + k);
        case 14: return to(rt, s + " ^ " + k);
        case 15: return to(rt, k);
        case 0x20: return read(rt, "static_cast<std::uint32_t>(static_cast<std::int8_t>(load8(" + a + ")))");
        case 0x21: return read(rt, "static_cast<std::uint32_t>(static_cast<std::int16_t>(load16(" + a + ")))");
        case 0x22: return read(rt, "load_left(" + a + ", " + t + ")");
        case 0x23: return read(rt, "load32(" + a + ")");
        case 0x24: return read(rt, "load8(" + a + ")");
        case 0x25: return read(rt, "load16(" + a + ")");
        case 0x26: return read(rt, "load_right(" + a + ", " + t + ")");
        case 0x28: return "store8(" + a + ", static_cast<std::uint8_t>(" + t + "));";
        case 0x29: return "store16(" + a + ", static_cast<std::uint16_t>(" + t + "));";
        case 0x2A: return "store_left(" + a + ", " + t + ");";
        case 0x2B: return "store32(" + a + ", " + t + ");";
        case 0x2E: return "store_right(" + a + ", " + t + ");";
        default: return "";
        }
    }

    bool here(u32 at) const { return at >= from_ && at < to_ && m_.starts.count(at); }
    // On to another block: straight there, or out when it is not in this piece.
    std::string go(u32 at) const { return here(at) ? std::format("goto L_{:05X};", at) : std::format("return leave(c, B + 0x{:X}u);", at); }

    std::string block(u32 start) {
        std::string text;
        u32 at = start, count = 0;
        const auto line = [&](const std::string &s) {
            if (!s.empty()) text += "    " + s + "\n";
        };
        const auto end = [&](const std::string &last) { return std::format("L_{:05X}:\n    budget -= {};\n", start, count) + text + last; };
        for (;; at += 4) {
            if (at != start && m_.starts.count(at)) return end(std::format("    if (over(budget)) return leave(c, B + 0x{:X}u);\n    {}\n", at, go(at)));
            if (!m_.done.count(at)) return end(std::format("    return leave(c, B + 0x{:X}u);\n", at));   // (for the interpreter)
            const u32 w = m_.text[at / 4], op = w >> 26, rs = w >> 21 & 31u, rt = w >> 16 & 31u, rd = w >> 11 & 31u;
            const Kind k = kind_of(w);
            ++count;
            if (k == Kind::Plain) {
                line(plain(at));
                continue;
            }
            ++count;
            const std::string s = reg(rs), t = reg(rt), slot = plain(at + 4);
            const u32 next = at + 8;
            if (k == Kind::Branch) {
                const std::string sign = "static_cast<std::int32_t>(" + s + ")";
                const std::string test = op == 1 ? sign + (rt & 1u ? " >= 0" : " < 0") : op == 4 ? s + " == " + t : op == 5 ? s + " != " + t : op == 6 ? sign + " <= 0" : sign + " > 0";
                const u32 target = branch_target(at, w);
                line("{");
                line("const bool taken = " + test + ";");
                if (op == 1 && (rt & 0x10u)) line(std::format("r[31] = B + 0x{:X}u;", next));
                line(slot);
                line(std::format("if (over(budget)) return leave(c, B + (taken ? 0x{:X}u : 0x{:X}u));", target, next));
                line("if (taken) " + go(target));
                line("}");
                return end("    " + go(next) + "\n");
            }
            if (k == Kind::Jump || k == Kind::Call) {
                const u32 target = (w & 0x03FFFFFFu) << 2;
                const bool own = m_.changed.count(at) != 0;
                if (k == Kind::Call) line(std::format("r[31] = B + 0x{:X}u;", next));
                line(slot);
                if (k == Kind::Jump && own && here(target)) {
                    line(std::format("if (over(budget)) return leave(c, B + 0x{:X}u);", target));
                    return end("    " + go(target) + "\n");
                }
                return end(own ? std::format("    return leave(c, B + 0x{:X}u);\n", target) : std::format("    return leave(c, 0x{:X}u);\n", target));
            }
            line("{");
            line("const std::uint32_t to = " + s + ";");
            if (k == Kind::CallRegister && rd) line(std::format("r[{}] = B + 0x{:X}u;", rd, next));
            line(slot);
            line("return leave(c, to);");
            return end("    }\n");
        }
    }
};

}

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: ioprecomp <folder with .IRX modules> <out dir>\n");
        return 1;
    }
    const fs::path out = argv[2];
    fs::create_directories(out);
    for (const auto &e : fs::directory_iterator(out))
        if (e.path().filename().string().rfind("iop_", 0) == 0) fs::remove(e.path());
    std::vector<fs::path> files;
    if (fs::is_directory(argv[1]))
        for (const auto &e : fs::directory_iterator(argv[1])) {
            std::string extension = e.path().extension().string();
            for (char &ch : extension) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            if (extension == ".IRX") files.push_back(e.path());
        }
    std::sort(files.begin(), files.end());
    std::string declared, rows;
    std::size_t count = 0;
    for (const fs::path &file : files) {
        Module m;
        m.name = file.stem().string();
        if (!load(file, m) || m.starts.empty()) {
            std::fprintf(stderr, "%s is not a module\n", file.filename().string().c_str());
            return 1;
        }
        std::string id;
        for (const char ch : m.name) id += std::isalnum(static_cast<unsigned char>(ch)) ? ch : '_';
        const std::string text = Writer(m, id).module();
        std::ofstream(out / ("iop_" + id + ".cpp"), std::ios::binary) << text;
        declared += "extern const ps2::iop::CodeModule k_" + id + ";\n";
        rows += "    &k_" + id + ",\n";
        ++count;
        std::size_t code = 0;
        for (u32 at = 0; at < m.text.size() * 4; at += 4) code += !m.skipped.count(at) && m.text[at / 4] != 0;
        std::printf("%-10s %6zu of %6zu instructions, %5zu blocks, %4zu functions, %zu left to the interpreter\n", m.name.c_str(), m.done.size(), code, m.starts.size(), m.functions.size(), m.given_up.size());
    }
    if (!count) rows = "    nullptr,\n";
    std::ofstream(out / "iop_table.cpp", std::ios::binary)
        << "#include \"ps2/iop_code.hpp\"\n\nnamespace gen_iop {\n" << declared << "\nconst ps2::iop::CodeModule *const kModules[] = {\n" << rows << "};\n}\n\nvoid register_generated_iop() { ps2::iop::register_code(gen_iop::kModules, " << count << "u); }\n";
    return 0;
}
