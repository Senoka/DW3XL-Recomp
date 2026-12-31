// Part of gpu.cpp (menu_wide.inl): every other page over the whole of a 16:9 screen.
//
// What the game draws is a battle's view (it says so itself: view_begins()), which it makes wide, or a page made for 4:3: the
// menus, the briefing, the pause menu, the results. A page is put together in the middle at its own width: 0 to 640 become 80 to
// 560. Lines and bars from edge to edge still are. What the page has at its edges, a wall or the stone round a window, goes on to
// both sides, darker the further out. Its 3D (the map, the officers) comes wide from the game like a battle's and is left alone:
// settings.cpp has the game make all of it for 16:9, so there is no moment at which it could be made for the wrong shape. So all pictures but a film's have the shape of the screen, and nothing has to switch.
struct Page {
    bool battle = false;       // in this picture a view has begun
    bool drawn[2] = {};        // of the two frames: made of pieces. Films are not: they are written there as they are
    bool view[2] = {};         // of the two frames: a battle's (for the log)
    bool alone = false;        // the picture is this one wall and nothing else (GAME OVER): the officer on it is cut off at the right, so it goes there
} g_page;

bool wide_menus() {
    static const bool wanted = ps2::settings::widescreen() && !std::getenv("PS2_MENU_NARROW");
    return wanted;
}
// Whether what is drawn now belongs to a page.
bool page_now(const State &st) {
    if (!wide_menus() || g_picture < 0 || g_page.battle) return false;
    return frame_of(static_cast<std::uint32_t>(st.ctx[(st.prim >> 9) & 1u].frame & 0x1FFu) * 32u) >= 0;
}

struct WingPart {
    std::uint32_t tbp;
    int wide;                // of the piece on the screen
    double columns, from, rows;   // so much of its outer edge is stone or wall alone, from that row on. 0 columns: the last one is drawn out, into the dark
};
constexpr WingPart kWingParts[] = {
    {0x39A0, 128, 28, 0, 76}, {0x1680, 288, 28, 0, 76}, {0x1920, 144, 28, 0, 76},   // the windows of the briefing and of the options
    {0x1A00, 80, 28, 150, 150}, {0x1680, 480, 40, 0, 448},                         // the choice of a stage: stone, and the map's ground
    {0x1900, 640, 18, 0, 448}, {0x1680, 640, 0, 0, 448},                           // the data base and the choice of an officer have writing on the wall
};

// Stone over and over shows. More of it goes on top in pieces with soft edges, from all the places it is found in, this way and
// that: columns from the outer edge, rows.
struct Stone {
    double c0, r0, c1, r1;
};
constexpr Stone kWindowStone[] = {{0, 0, 60, 32}, {0, 0, 28, 78}, {0, 416, 60, 448}, {0, 370, 28, 448}}, kStageStone[] = {{0, 110, 28, 220}, {0, 220, 28, 330}};

// The side of the screen beside `v`, a tall sprite whose edge is the page's: its outermost part, over and over, each time turned round.
// `span`: how far it is from there to the edge of the screen.
void page_wing(const State &st, const Vertex *v, int ofx, int ofy, bool right, double span, double own = 0) {
    const double u0 = v[0].u, u1 = v[1].u, t0 = v[0].v, t1 = v[1].v, tall = (static_cast<int>(v[1].y) - static_cast<int>(v[0].y)) / 16.0;
    const int wide = (static_cast<int>(v[1].x) - static_cast<int>(v[0].x)) / 16;
    const std::uint32_t tbp = static_cast<std::uint32_t>(st.ctx[(st.prim >> 9) & 1u].tex0) & 0x3FFFu;
    double columns = std::min(107.0, static_cast<double>(wide)), rows = std::fabs(t1 - t0) / 16, from = 0;
    for (const WingPart &w : kWingParts)
        if (w.tbp == tbp && w.wide == wide) columns = w.columns, rows = w.rows, from = w.from;
    const double across = (u1 - u0) / wide, down = (t1 - t0) / tall;   // sixteenths of a texel a dot
    if (own > 0) columns = own;
    const bool drawn_out = columns == 0 && !g_page.alone;
    if (columns == 0) columns = g_page.alone ? 80 : 107;
    const double step = columns * kMenuNarrow, high = rows * 16 / std::fabs(down);
    State s = st;
    s.prim = (st.prim & ~7ull) | 3u | 8u;   // triangles, each corner with its own colour
    const double top = (static_cast<int>(v[0].y) - ofy) / 16.0;
    const auto corner = [&](double x, double y, double u, double t) {
        Vertex c = v[1];
        c.x = static_cast<std::uint32_t>(static_cast<int>(std::lround(x * 16)) + ofx), c.y = static_cast<std::uint32_t>(static_cast<int>(std::lround((top + y) * 16)) + ofy);
        c.u = static_cast<std::uint32_t>(std::max(std::lround(u), 0l)), c.v = static_cast<std::uint32_t>(std::max(std::lround(t), 0l));
        const double light = 1 - (drawn_out ? 1.0 : g_page.alone || own > 0 ? 0.95 : 0.6) * std::clamp((right ? x - (640 - span) : span - x) / 80, 0.0, 1.0);
        c.r = static_cast<std::uint8_t>(v[1].r * light), c.g = static_cast<std::uint8_t>(v[1].g * light), c.b = static_cast<std::uint8_t>(v[1].b * light);
        return c;
    };
    const double begin = t0 + (down < 0 ? -16 : 16) * from;
    const double edge = right ? u1 - (drawn_out ? 16 : 0) : u0, in = drawn_out ? 0 : (right ? -across : across) / kMenuNarrow;   // of the texture: at the page's edge, and from there a dot of the screen towards its middle
    for (int i = 0; i * step < span; ++i) {
        const double a = i * step, b = std::min(a + step, span);
        const double ua = i % 2 ? edge + in * step : edge, ub = ua + (i % 2 ? -in : in) * (b - a);
        const double xa = right ? 640 - span + a : span - a, xb = right ? 640 - span + b : span - b;
        for (int j = 0; j * high < tall - 0.01; ++j) {
            const double ya = j * high, yb = std::min(ya + high, tall);
            const double ta = j % 2 ? begin + down * high : begin, tb = ta + (j % 2 ? -down : down) * (yb - ya);
            const Vertex q[4] = {corner(xa, ya, ua, ta), corner(xb, ya, ub, ta), corner(xa, yb, ua, tb), corner(xb, yb, ub, tb)};
            draw_piece(s, q, 3), draw_piece(s, q + 1, 3);
        }
    }
    const bool window = drawn_out ? false : tbp == 0x39A0u || (tbp == 0x1680u && wide == 288) || tbp == 0x1920u, stage = tbp == 0x1A00u;
    if (!window && !stage) return;
    Context &c = s.ctx[(s.prim >> 9) & 1u];
    const std::uint64_t left = right ? static_cast<std::uint64_t>(640 - span) : 0, last = right ? 639 : static_cast<std::uint64_t>(span) - 1;
    c.scissor = (c.scissor & ~0x07FF07FFull) | left | last << 16;
    struct Again {   // (the setups are told of a change that no register write made)
        Again() { ++g_setup_generation; }
        ~Again() { ++g_setup_generation; }
    } again;
    const Stone *const from_these = window ? kWindowStone : kStageStone;
    const unsigned kinds = window ? 4 : 2;
    constexpr int kPieces = 56;
    for (int i = 0; i < kPieces; ++i) {
        const Stone &p = from_these[(static_cast<unsigned>(i) * 7u + (i >> 2)) % kinds];
        const double hx = (p.c1 - p.c0) * 0.5 * kMenuNarrow, hy = (p.r1 - p.r0) * 0.5 * 16 / std::fabs(down);
        const double cx = (right ? 640 - span : 0) + span * std::fmod(0.5 + i * 0.7548777, 1.0), cy = tall * std::fmod(0.5 + i * 0.5698403, 1.0);
        const bool over = i & 1, upside = (i >> 1) & 1;
        const auto at = [&](double x, double y, double solid) {   // -1 to 1 from its middle
            const double u = (p.c0 + (p.c1 - p.c0) * (over ? 1 - x : 1 + x) * 0.5) * across * (right ? -1 : 1), t = (p.r0 + (p.r1 - p.r0) * (upside ? 1 - y : 1 + y) * 0.5) * (down < 0 ? -16 : 16);
            Vertex q = corner(cx + x * hx, cy + y * hy, (right ? u1 : u0) + u, t0 + t);
            q.a = static_cast<std::uint8_t>(q.a * solid);
            return q;
        };
        constexpr double kIn = 0.35;
        const double ring[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (int k = 0; k < 4; ++k) {
            const double *a = ring[k], *b = ring[(k + 1) % 4];
            const Vertex q[5] = {at(0, 0, 1), at(a[0] * kIn, a[1] * kIn, 1), at(b[0] * kIn, b[1] * kIn, 1), at(a[0], a[1], 0), at(b[0], b[1], 0)};
            draw_piece(s, q, 3), draw_piece(s, q + 1, 3), draw_piece(s, q + 2, 3);
        }
    }
}

int page_x(int x, int ofx) { return static_cast<int>(std::lround((x - ofx) * kMenuNarrow)) + 80 * 16 + ofx; }

bool page_piece(const State &st, const Vertex *v) {
    const Context &c = st.ctx[(st.prim >> 9) & 1u];
    const std::uint32_t prim = static_cast<std::uint32_t>(st.prim) & 7u, tbp = static_cast<std::uint32_t>(c.tex0) & 0x3FFFu;
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu), ofy = static_cast<int>(c.xyoffset >> 32 & 0xFFFFu);
    if (!(st.prim & 0x100u)) return false;   // 3D (all that is laid out flat has its texture by the texel)
    const bool textured = st.prim & 0x10u;
    const int n = prim == 6 ? 2 : prim == 0 ? 1 : prim < 3 ? 2 : 3;
    if (g_page.alone && prim == 6 && textured) {
        static const bool tell = std::getenv("PS2_PAGE_LOG") != nullptr;   // (test aid)
        if (tell) std::fprintf(stderr, "[page] frame %llu: a wall alone\n", static_cast<unsigned long long>(frame_count()));
        Vertex w[2] = {v[0], v[1]};
        w[0].x = static_cast<std::uint32_t>(160 * 16 + ofx), w[1].x = static_cast<std::uint32_t>(640 * 16 + ofx);
        draw_piece(st, w, 2);
        page_wing(st, v, ofx, ofy, false, 160);
        return true;
    }
    if (textured && frame_of(tbp) >= 0) return false;   // the picture itself, or the one before
    int lo[2] = {1 << 20, 1 << 20}, hi[2] = {-(1 << 20), -(1 << 20)};
    for (int i = 0; i < n; ++i) {
        const int at[2] = {static_cast<int>(v[i].x) - ofx, static_cast<int>(v[i].y) - ofy};
        for (int a = 0; a < 2; ++a) lo[a] = std::min(lo[a], at[a]), hi[a] = std::max(hi[a], at[a]);
    }
    const bool across = lo[0] <= 0 && hi[0] >= 640 * 16, thin = hi[1] - lo[1] <= 20 * 16;
    const bool edges = !textured || (across && thin);
    const bool line = tbp == 0x37A0u && (c.tex0 >> 37 & 0x3FFFu) == 0x3EABu && hi[1] - lo[1] >= 3 * 16;   // from a name to its place on the map (CONDITIONS): begins at 42.5
    Vertex w[3];
    for (int i = 0; i < n; ++i) {
        w[i] = v[i];
        const int x = static_cast<int>(v[i].x) - ofx;
        if (line && static_cast<int>(v[i].y) - ofy != 42 * 16 + 8) continue;
        w[i].x = static_cast<std::uint32_t>(edges && x <= 0 && x >= -8 * 16 ? ofx : edges && x >= 640 * 16 && x <= 648 * 16 ? 640 * 16 + ofx : page_x(static_cast<int>(v[i].x), ofx));
    }
    draw_piece(st, w, n);
    if (prim != 6 || !textured) return true;
    if (hi[1] - lo[1] >= 200 * 16 && v[1].y > v[0].y && v[1].x != v[0].x) {
        Vertex t[2] = {v[0], v[1]};
        if (t[0].x > t[1].x) std::swap(t[0].x, t[1].x), std::swap(t[0].u, t[1].u);   // (the right half of a window is the left one turned round)
        const int slides = tbp == 0x1C40u ? 107 * 16 : 16;   // (the points' window moves across)
        if (lo[0] <= 0 && lo[0] > -slides) page_wing(st, t, ofx, ofy, false, (page_x(static_cast<int>(t[0].x), ofx) - ofx) / 16.0);
        if (hi[0] >= 640 * 16 && hi[0] < 640 * 16 + slides) page_wing(st, t, ofx, ofy, true, 640 - (page_x(static_cast<int>(t[1].x), ofx) - ofx) / 16.0);
    } else if ((tbp == 0x2560u || tbp == 0x2680u) && hi[0] - lo[0] == 320 * 16 && hi[1] - lo[1] == 32 * 16 && lo[0] > -320 * 16 && lo[0] <= 0) {
        Vertex open[2] = {v[0], v[1]};   // the data base's names come out of the screen's edge
        open[0].x = static_cast<std::uint32_t>(ofx), open[1].x = w[0].x, open[1].u = v[0].u + 16;
        draw_piece(st, open, 2);
    }
    return true;
}
