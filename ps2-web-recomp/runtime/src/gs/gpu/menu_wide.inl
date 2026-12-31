// Part of gpu.cpp: the main menu over the whole of a 16:9 screen (WIDESCREEN), with nothing stretched.
//
// It is made of flat pieces: the wall, on it the rings and balls that hang on the left edge, and the figure, the mode's sign and
// its choices that hang on the right one. On a wider screen each group stays on its edge, the sign's plain middle bridges the
// gap, and the wall goes on as its own mirror image. The title has the same wall, with the logo and its words in the middle.
// A picture is known by its first two pieces, the wall and the large ring or the logo, so its shape goes with the picture itself, and not with a moment (present()).

struct MenuWide {
    bool waits = false;            // the wall has come: what comes next tells whether this is the menu
    State state;
    Vertex wall[2];
    bool now = false;              // this picture is
    bool before = false;           // the one before it was
    bool title = false;            // or the title
} g_menu_wide;

void draw_piece(const State &st, const Vertex *v, int count);

constexpr double kMenuNarrow = 0.75;   // a 4:3 dot's width on a 16:9 screen
constexpr double kMenuGap = 160.0;     // what a wide screen has more, in its own dots

#include "page_wide.inl"

void menu_put(const State &st, const Vertex *v, int ofx, double x0, double u0, double x1, double u1) {
    Vertex w[2] = {v[0], v[1]};
    w[0].x = static_cast<std::uint32_t>(static_cast<int>(std::lround(x0 * 16)) + ofx), w[1].x = static_cast<std::uint32_t>(static_cast<int>(std::lround(x1 * 16)) + ofx);
    w[0].u = static_cast<std::uint32_t>(std::lround(u0)), w[1].u = static_cast<std::uint32_t>(std::lround(u1));
    draw_piece(st, w, 2);
}
// (`next`: the palette on the card by now, which the wall's takes the place of for a moment)
void menu_wall(bool wide, std::uint64_t next) {
    MenuWide &m = g_menu_wide;
    m.waits = false;
    const std::uint64_t own = m.state.ctx[(m.state.prim >> 9) & 1u].tex0;
    load_clut(own, m.state.texclut);
    struct Back {
        std::uint64_t tex0, texclut;
        ~Back() { load_clut(tex0, texclut); }
    } back{next, m.state.texclut};
    if (!wide) {
        page_piece(m.state, m.wall);
        return;
    }
    const int ofx = static_cast<int>(m.state.ctx[(m.state.prim >> 9) & 1u].xyoffset & 0xFFFFu);
    const double u0 = m.wall[0].u, u1 = m.wall[1].u;
    menu_put(m.state, m.wall, ofx, 0, u0, 480, u1);
    menu_put(m.state, m.wall, ofx, 480, u1 - 16, 640, u1 - 16 - (u1 - u0) / 3);
}

// Whether the piece is dealt with.
bool menu_piece(const State &st, const Vertex *v) {
    MenuWide &m = g_menu_wide;
    if (!page_now(st)) return false;
    g_page.drawn[g_picture] = true;
    if (!m.waits && !m.now && (st.prim & 0x117u) != 0x116u) return page_piece(st, v);
    const Context &c = st.ctx[(st.prim >> 9) & 1u];
    const std::uint32_t tbp = static_cast<std::uint32_t>(c.tex0) & 0x3FFFu, psm = static_cast<std::uint32_t>(c.tex0 >> 20) & 0x3Fu, prim = static_cast<std::uint32_t>(st.prim) & 7u;
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu);
    const auto x = [&](int i) { return (static_cast<int>(v[i].x) - ofx) / 16.0; };
    const bool sprite = prim == 6, textured = st.prim & 0x10u, flat = textured && (st.prim & 0x100u);
    if (m.waits) {
        const bool ring = sprite && flat && tbp == 0x2560u && psm == PSMT4 && v[1].u - v[0].u == 480 * 16 && v[1].v - v[0].v == 448 * 16;   // (it grows when the menu opens)
        m.title = sprite && flat && tbp == 0x1AE0u && psm == PSMT8 && x(0) == 0 && x(1) == 640 && v[1].u - v[0].u == 640 * 16;
        m.now = ring || m.title || (!textured && m.before);
        g_page.alone = !textured;   // (the dark over it while it fades: the wall is all there is)
        menu_wall(m.now, c.tex0);
        g_page.alone = false;
    } else if (!m.now && sprite && flat && tbp == 0x1680u && psm == PSMT8 && x(0) == 0 && x(1) == 640 && v[1].u - v[0].u == 640 * 16 && v[1].v - v[0].v == 448 * 16) {
        m.waits = true, m.state = st, m.wall[0] = v[0], m.wall[1] = v[1];
        return true;
    }
    if (!m.now) return page_piece(st, v);
    if (!textured) return false;   // (it fades as a whole)
    if (!m.title && sprite && flat && (tbp == 0x1FC0u || tbp == 0x2020u || tbp == 0x22C0u)) {   // the sign: its left end stays with the ball in front of it
        const double u0 = v[0].u, u1 = v[1].u, x0 = x(0), x1 = x(1), cut = u0 + 78 * 16;
        if (u1 - u0 > 100 * 16 && x1 > x0) {
            const double at = (x0 + (x1 - x0) * (cut - u0) / (u1 - u0)) * kMenuNarrow;
            menu_put(st, v, ofx, x0 * kMenuNarrow, u0, at, cut);
            menu_put(st, v, ofx, at, cut, at + kMenuGap, cut + 1);
            menu_put(st, v, ofx, at + kMenuGap, cut, x1 * kMenuNarrow + kMenuGap, u1);
            return true;
        }
    }
    const bool left = tbp == 0x2560u || tbp == 0x2760u || tbp == 0x2320u || tbp == 0x24A0u || tbp == 0x23E0u;   // the rings, the balls, their glow and words
    const int n = sprite ? 2 : prim == 0 ? 1 : prim < 3 ? 2 : 3;
    Vertex w[3];
    for (int i = 0; i < n; ++i) {
        w[i] = v[i];
        w[i].x = static_cast<std::uint32_t>(static_cast<int>(std::lround((x(i) * kMenuNarrow + (m.title ? kMenuGap / 2 : left ? 0 : kMenuGap)) * 16)) + ofx);
    }
    draw_piece(st, w, n);
    if (m.title && sprite && flat && tbp == 0x1AE0u && x(0) == 0 && x(1) == 640) {   // the title's picture goes on into the dark: at the left a shoulder, at the right scales
        const int ofy = static_cast<int>(c.xyoffset >> 32 & 0xFFFFu);
        page_wing(st, v, ofx, ofy, false, 80, 34), page_wing(st, v, ofx, ofy, true, 80, 11);
    }
    return true;
}
// Another picture begins: `frame` is what it is drawn to.
void menu_begins(int frame) {
    MenuWide &m = g_menu_wide;
    if (m.waits) {   // the wall alone, between title and menu: as the picture before it
        m.now = m.before;
        g_page.alone = true;
        menu_wall(m.now, m.state.ctx[(m.state.prim >> 9) & 1u].tex0);
    }
    g_page.alone = false;
    m.before = m.now;
    m.now = m.title = false;
    g_page.battle = false;
    if (frame >= 0) g_page.drawn[frame] = g_page.view[frame] = false;
}
// Whether the picture in `frame` goes over the whole screen: all but a film.
bool menu_shape(int frame, bool scene) { return wide_menus() && frame >= 0 ? g_page.drawn[frame] : scene; }
