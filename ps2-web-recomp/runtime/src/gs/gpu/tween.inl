// Part of gpu.cpp: FRAME RATE, more pictures than the 60 a second in which the game moves (ps2/tween.hpp).
//
// The game draws each picture into one of its two frames while the other is shown. With FRAME RATE above 60 a picture's work
// (its jobs) is not carried out as it comes but kept until the game shows that picture, and is then done once for every moment
// the screen wants, with all corners on their way from the picture before to this one: straight through the world (x w, y w,
// z w, w), not over the screen. The last moment is the game's own picture. Since the jobs are the same each time, only the
// graphics card has more to do: its own small program puts the corners in their places (kTweenShader), and a person's bones,
// from which it makes the bodies anyway.
//
// The thread that puts batches together notes what each run of corners is (tween_part); the one that sorts them into tiles
// finds them again in the picture before (tween_match): the same texture, as many corners, the same places on the texture,
// nearest to where the camera's own movement would have put them. What is not found is taken to stand still in the world. The
// thread that hands work to the card keeps the pictures and the time (tween_show).

void tween_drop(Job *job);
struct FxMemory;

// ---- Noting (the thread that builds batches)

struct TweenOptions {
    int forced = 0;      // PS2_TWEEN=<n>: that many moments a picture, always, without waiting (runs without a window too)
    bool still = false;  // PS2_TWEEN_STILL=1: every moment is the game's own picture (is it the same each time?)
    bool log = false;    // PS2_TWEEN_LOG=1
};
const TweenOptions &tween_options() {
    static const TweenOptions o = [] {
        TweenOptions t;
        if (const char *e = std::getenv("PS2_TWEEN")) t.forced = std::clamp(std::atoi(e), 0, 16);
        t.still = std::getenv("PS2_TWEEN_STILL") != nullptr;
        t.log = std::getenv("PS2_TWEEN_LOG") != nullptr;
        return t;
    }();
    return o;
}

std::mutex g_screen_mutex;
ps2::tween::Screen g_screen;
std::atomic<double> g_screen_rate{0};
std::atomic<bool> g_screen_waits{false};
std::atomic<std::uint64_t> g_frame_started{0}, g_shown_pictures{0};

// The most pictures a second that are wanted; 60: only the game's own.
double tween_rate() {
    const double asked = ps2::settings::frame_rate();
    if (asked <= 60) return 60;
    const double hz = g_screen_rate.load(std::memory_order_relaxed);
    if (g_screen_waits.load(std::memory_order_relaxed) && hz > 0) return hz > 66 ? std::min(asked, hz) : 60;
    return asked;
}
// Finding the parts again took too long for some pictures in a row (tween_take): so many go by without pictures in between, and the
// game keeps its speed.
std::atomic<int> g_tween_rest{0};
const double kTweenMost = [] { const char *e = std::getenv("PS2_TWEEN_MOST"); return e ? std::atof(e) : 9.0; }();  // ms (test aid: less, and it rests here too)

bool tween_wanted() {
    if (g_tween_rest.load(std::memory_order_relaxed) > 0 && !tween_options().forced) {
        g_tween_rest.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }
    if (g_mode != Mode::primary || !g_hw_on || !g_thread || !g_thread->split || g_profile_out) return false;
    return tween_options().forced || (g_surface && tween_rate() > 60);
}

TweenNotes *tween_notes() {
    if (!g_batch.tween) g_batch.tween = new TweenNotes;
    return g_batch.tween;
}
std::vector<TweenCamera> g_tween_new_cameras;

// `vertices` corners the batch is about to get at `vat`.
// (tri, tris: its triangles among the batch's, and hem: it is no person, for the native way, native.inl)
void tween_part(const SetupCache &cache, std::uint32_t vat, std::uint32_t vertices, const void *owner, std::uint32_t tri = 0, std::uint32_t tris = 0, bool hem = false) {
    TweenPart p;
    p.tri = tri, p.tris = tris, p.hem = hem;
    p.key = cache.look * 0x9E3779B97F4A7C15ull ^ vertices;
    p.vat = vat, p.vcount = vertices;
    p.offset = g_tween_offset;
    p.camera = static_cast<std::int16_t>(g_tween_view ? g_tween_cameras - 1 : -1);
    p.people = owner != nullptr, p.owner = owner;
    p.textured = (cache.flags & 2u) != 0;
    p.depth = p.textured && !(cache.flags & 16u);
    TweenNotes &n = *tween_notes();
    if (!g_tween_new_cameras.empty()) n.cameras.insert(n.cameras.end(), g_tween_new_cameras.begin(), g_tween_new_cameras.end()), g_tween_new_cameras.clear();
    n.parts.push_back(p);
}
void tween_pose(std::uint64_t key, std::uint32_t slot, std::uint32_t words, const void *owner) {
    TweenPart p;
    p.key = key * 0x9E3779B97F4A7C15ull ^ words;
    p.vat = slot, p.vcount = words;
    p.offset = g_tween_offset;
    p.camera = static_cast<std::int16_t>(g_tween_view ? g_tween_cameras - 1 : -1);
    p.people = p.pose = true, p.owner = owner;
    TweenNotes &n = *tween_notes();
    if (!g_tween_new_cameras.empty()) n.cameras.insert(n.cameras.end(), g_tween_new_cameras.begin(), g_tween_new_cameras.end()), g_tween_new_cameras.clear();
    n.parts.push_back(p);
}

// ---- Finding again (the thread that sorts into tiles)

struct TweenKnown {
    TweenPart part;
    const std::uint32_t *words;    // its first corner's
    std::int32_t next = -1;        // the next with the same key
    float went[2] = {};            // from its place in the picture before
    float at[3] = {};              // a person: the first bone's place on the screen, and how far away
    bool taken = false, by_q = false;
};
struct TweenSight {                // a camera
    float m[16] = {};
    std::uint32_t view = 0;
    bool good = false;             // the picture before had it too, and it is the same shot
    double back[16] = {};          // from a place in this picture to the one in the picture before
    __m128 rows[4] = {};           // the same in floats
    double a = 0, b = 1;           // a depth is a + b / w
    double pixels = 0, length = 1; // how many a unit is, at w = 1; how much w a unit further away is
};
struct TweenPicture {
    std::vector<TweenKnown> parts;
    std::vector<std::int32_t> heads;
    std::vector<TweenSight> cameras;
    std::vector<Job *> jobs;       // whose memory the corners are in
    void clear() {
        for (Job *j : jobs) tween_drop(j);
        parts.clear(), heads.clear(), cameras.clear(), jobs.clear();
    }
};
struct TweenFinder {
    TweenPicture now, before;
    std::int32_t expected = 0;     // the part of the picture before that comes next
    float along[2] = {};           // how far the last flat part had moved: a panel slides as one, and its letters look alike
    const void *owner = nullptr;   // whose the last part was that was found, in a row with the one before it: their things come in the same order
    std::vector<float> from;       // of the job under way, four a corner
    std::vector<TweenMove> moves;
    std::vector<TweenRecords> remakes;
    std::vector<float> place;      // of the batch under way: x and y of each corner in the picture before
    // for the log
    std::uint64_t again = 0, in_order = 0, stand = 0, lost = 0, still = 0, people = 0, corners = 0, pictures = 0;
    double ms = 0;
    double spent = 0;              // on this picture
    int slow = 0;                  // pictures in a row that took too long
} g_finder;
constexpr std::uint32_t kTweenHeads = 1u << 12;

bool tween_invert(const double *m, double *out) {
    double a[4][8];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 8; ++j) a[i][j] = j < 4 ? m[i * 4 + j] : j - 4 == i;
    for (int c = 0; c < 4; ++c) {
        int best = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[best][c])) best = r;
        if (!(std::fabs(a[best][c]) > 1e-12)) return false;
        if (best != c) std::swap(a[best], a[c]);
        const double by = 1.0 / a[c][c];
        for (double &x : a[c]) x *= by;
        for (int r = 0; r < 4; ++r) {
            if (r == c) continue;
            const double f = a[r][c];
            for (int j = 0; j < 8; ++j) a[r][j] -= f * a[c][j];
        }
    }
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = a[i][j + 4];
    return true;
}

// Whether `now` is the same shot a moment after `then` (a cut to another place is no movement); `turned`: the first one's inverse.
bool tween_same_shot(const float *now, const float *then, double *turned) {
    double m[16], n[16], in[16];
    for (int i = 0; i < 16; ++i) m[i] = now[i], n[i] = then[i];
    const auto length = [](const double *a) { return std::sqrt(a[3] * a[3] + a[7] * a[7] + a[11] * a[11]); };
    const double lm = length(m), ln = length(n);
    if (!std::isfinite(lm) || !std::isfinite(ln) || lm < 1e-6 || ln < 1e-6 || !tween_invert(m, turned) || !tween_invert(n, in)) return false;
    const auto eye = [](const double *a, const double *i, double l, double *e) {  // where x, y and w are nothing (fx.inl)
        const double A = (a[2] * a[3] + a[6] * a[7] + a[10] * a[11]) / (l * l), B = a[14] - A * a[15];
        for (int j = 0; j < 3; ++j) e[j] = i[8 + j] * B;
    };
    double e[3], f[3];
    eye(m, turned, lm, e), eye(n, in, ln, f);
    const double far = (e[0] - f[0]) * (e[0] - f[0]) + (e[1] - f[1]) * (e[1] - f[1]) + (e[2] - f[2]) * (e[2] - f[2]);
    const double way = (m[3] * n[3] + m[7] * n[7] + m[11] * n[11]) / (lm * ln);
    return far < 300.0 * 300.0 && way > 0.9;
}

void tween_camera(const TweenCamera &c) {
    TweenFinder &g = g_finder;
    TweenSight s;
    std::memcpy(s.m, c.m, sizeof s.m);
    s.view = c.view;
    const TweenSight *was = nullptr;
    for (const TweenSight &b : g.before.cameras)
        if (b.view == c.view) was = &b;
    double inverse[16];
    if (was && tween_same_shot(s.m, was->m, inverse)) {
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) {
                double sum = 0;
                for (int k = 0; k < 4; ++k) sum += inverse[i * 4 + k] * was->m[k * 4 + j];
                s.back[i * 4 + j] = sum;
            }
        const double l = std::sqrt(static_cast<double>(s.m[3]) * s.m[3] + static_cast<double>(s.m[7]) * s.m[7] + static_cast<double>(s.m[11]) * s.m[11]);
        const double k = (s.m[0] * s.m[3] + s.m[4] * s.m[7] + s.m[8] * s.m[11]) / (l * l);
        const double x = s.m[0] - k * s.m[3], y = s.m[4] - k * s.m[7], z = s.m[8] - k * s.m[11];
        s.pixels = std::sqrt(x * x + y * y + z * z), s.length = l;
        s.a = (static_cast<double>(s.m[2]) * s.m[3] + static_cast<double>(s.m[6]) * s.m[7] + static_cast<double>(s.m[10]) * s.m[11]) / (l * l), s.b = s.m[14] - s.a * s.m[15];
        for (int i = 0; i < 4; ++i) s.rows[i] = _mm_set_ps(static_cast<float>(s.back[i * 4 + 3]), static_cast<float>(s.back[i * 4 + 2]), static_cast<float>(s.back[i * 4 + 1]), static_cast<float>(s.back[i * 4]));
        s.good = true;
    }
    g.now.cameras.push_back(s);
}

struct TweenCorner {  // as the game has it, x and y on the GS's own field
    float x, y, z, s, t, w, deep;  // w: one over Q; deep: how far away it is
    std::uint32_t colour;
};
inline TweenCorner tween_corner(const std::uint32_t *v, const TweenPart &p) {
    TweenCorner c;
    c.x = u2f(v[0]) + static_cast<float>(p.offset & 0xFFFFu) * 0.0625f;
    c.y = u2f(v[1]) + static_cast<float>(p.offset >> 16) * 0.0625f;
    c.z = static_cast<float>(v[2]);
    if (g_native) c.z *= 0.0625f;  // (all 28 bits in one: vertex_words)
    else if (v[7] & 0x8000u && v[2] < 0x10000u && !p.people) c.z += static_cast<float>(v[7] >> 8 & 15u) * 0.0625f;  // ("Finer depth")
    c.colour = v[3];
    c.s = u2f(v[4]), c.t = u2f(v[5]);
    c.w = 1.0f;
    if (p.depth) {
        const float q = u2f(v[6]);
        c.w = q > 1e-20f && q < 1e20f ? 1.0f / q : 0.0f;  // 0: behind the camera, or nothing sensible
    }
    return c;
}
// How far away a depth is.
inline float tween_deep(const TweenSight &s, float z) { return static_cast<float>(s.b / std::max(static_cast<double>(z) - s.a, 0.02)); }
inline void tween_full(const TweenCorner &c, float *to) { to[0] = c.x * c.w, to[1] = c.y * c.w, to[2] = c.z * c.w, to[3] = c.w; }
inline void tween_back(const double *m, const float *p, float *to) {
    const double x = p[0], y = p[1], z = p[2], w = p[3];
    for (int i = 0; i < 4; ++i) to[i] = static_cast<float>(x * m[i] + y * m[4 + i] + z * m[8 + i] + w * m[12 + i]);
}

bool tween_same_hue(std::uint32_t a, std::uint32_t b) {  // white and blue are not; brighter and darker are
    float c[3], d[3], m = 1, n = 1;
    for (int i = 0; i < 3; ++i) c[i] = static_cast<float>(a >> (8 * i) & 255u), d[i] = static_cast<float>(b >> (8 * i) & 255u), m = std::max(m, c[i]), n = std::max(n, d[i]);
    if (m < 24 || n < 24) return true;
    for (int i = 0; i < 3; ++i)
        if (std::fabs(c[i] / m - d[i] / n) > 0.3f) return false;
    return true;
}

struct TweenProbe {
    TweenCorner at[3];
    float guess[3][2];     // where the camera alone would have had it
    std::uint32_t index[3];
    int count = 0;
    bool guessed = false, tile = false, by_q = false;
};

// How far part `b` of the picture before is from where the camera alone would have `p`; over 1e8: it is another one.
float tween_apart(const TweenPart &p, const TweenProbe &probe, const TweenKnown &b) {
    if (b.taken || b.part.key != p.key || b.part.pose || b.by_q != probe.by_q || (b.part.camera >= 0) != (p.camera >= 0)) return 1e9f;
    float far = 0, off[3][2] = {};
    TweenCorner q[3];
    for (int i = 0; i < probe.count; ++i) {
        q[i] = tween_corner(b.words + static_cast<std::size_t>(probe.index[i]) * kVertexWords, b.part);
        const TweenCorner &c = probe.at[i];
        if (p.textured) {
            const float u = c.s * c.w, v = c.t * c.w;
            if (!(std::fabs(u - q[i].s * q[i].w) < 1e-3f * (1.0f + std::fabs(u))) || !(std::fabs(v - q[i].t * q[i].w) < 1e-3f * (1.0f + std::fabs(v)))) return 1e9f;
        }
        off[i][0] = q[i].x - (probe.guessed ? probe.guess[i][0] : c.x), off[i][1] = q[i].y - (probe.guessed ? probe.guess[i][1] : c.y);
        far = std::max(far, std::max(std::fabs(off[i][0]), std::fabs(off[i][1])));
    }
    if (far > 15.0f && !tween_same_hue(probe.at[probe.count / 2].colour, q[probe.count / 2].colour)) return 1e9f;
    if (probe.tile && far > 0.5f) {  // it may drift, not become another one: about as large and as far away as it was
        float size = 0, change = 0;
        for (int i = 1; i < probe.count; ++i) {
            size = std::max({size, std::fabs(probe.at[i].x - probe.at[0].x), std::fabs(probe.at[i].y - probe.at[0].y), std::fabs(q[i].x - q[0].x), std::fabs(q[i].y - q[0].y)});
            change = std::max({change, std::fabs(off[i][0] - off[0][0]), std::fabs(off[i][1] - off[0][1])});
        }
        const float z = probe.at[0].z, y = q[0].z;
        if (change > 2.0f + 0.3f * size || std::fabs(z - y) > 0.3f * std::max(z, y) + 16) return 1e9f;
    }
    return far;
}

// The game cuts large pieces of ground and walls off where the picture ends (3.5 dots below and above it), and has nothing
// beyond. Where the camera saw more there a moment ago such a corner would leave a gap. So it came from where the edge it was cut
// from met the picture's end then: it slides along that. Which side of the picture a corner lies on (1 left, 2 right, 4 below, 8 above):
inline int tween_side(float x, float y) {
    return (std::fabs(x) < 0.6f ? 1 : 0) | (std::fabs(x - 640.0f) < 0.6f ? 2 : 0) | (std::fabs(y - 227.6f) < 0.3f ? 4 : 0) | (std::fabs(y + 3.6f) < 0.3f ? 8 : 0);
}
// A part's corners (`words`) and where they came from (`f`, four each); `firsts`: its triangles' first corners, one every `stride` words, counted from corner `vat`.
void tween_hem(const std::uint32_t *words, std::uint32_t corners, float *f, const std::uint32_t *firsts, std::size_t stride, std::uint32_t triangles, std::uint32_t vat) {
    static std::vector<int> side;
    static std::vector<float> made;
    side.resize(corners), made.assign(f, f + static_cast<std::size_t>(corners) * 4);
    const auto place = [&](std::uint32_t i, int axis) { return u2f(words[static_cast<std::size_t>(i) * kVertexWords + static_cast<std::uint32_t>(axis)]); };
    for (std::uint32_t i = 0; i < corners; ++i) side[i] = tween_side(place(i, 0), place(i, 1));
    const auto same = [&](std::uint32_t a, std::uint32_t b) { return a == b || (place(a, 0) == place(b, 0) && place(a, 1) == place(b, 1)); };
    for (std::uint32_t i = 0; i < corners; ++i) {
        const float *own = made.data() + static_cast<std::size_t>(i) * 4;
        if (!side[i] || !(own[3] > 0)) continue;
        for (const int which : {1, 2, 4, 8}) {
            if (!(side[i] & which)) continue;
            const int axis = which > 2;
            const float at = place(i, axis), here = own[axis] / own[3];
            if ((which & 9) ? here <= at : here >= at) continue;  // (it was beyond: nothing is missing)
            float *t = f + static_cast<std::size_t>(i) * 4;
            t[axis] = at * t[3];
            // The edge: one of its triangles' that no other triangle has, and that leads into the picture.
            bool found = false;
            for (std::uint32_t k = 0; k < triangles && !found; ++k) {
                const std::uint32_t v = firsts[static_cast<std::size_t>(k) * stride] - vat;
                int c = -1;
                for (int n = 0; n < 3; ++n)
                    if (same(v + static_cast<std::uint32_t>(n), i)) c = n;
                if (c < 0) continue;
                for (int n = 1; n < 3 && !found; ++n) {
                    const std::uint32_t other = v + static_cast<std::uint32_t>((c + n) % 3);
                    if (side[other] & which) continue;
                    int times = 0;
                    for (std::uint32_t q = 0; q < triangles; ++q) {
                        const std::uint32_t u = firsts[static_cast<std::size_t>(q) * stride] - vat;
                        bool a = false, b = false;
                        for (std::uint32_t m = 0; m < 3; ++m) a = a || same(u + m, i), b = b || same(u + m, other);
                        times += a && b;
                    }
                    const float *in = made.data() + static_cast<std::size_t>(other) * 4;
                    if (times != 1 || !(in[3] > 0)) continue;
                    const float down = (own[axis] - in[axis]) - at * (own[3] - in[3]), by = (at * own[3] - own[axis]) / down;
                    if (!(by >= 0) || by > 4) continue;
                    float slid[4];
                    for (int m = 0; m < 4; ++m) slid[m] = own[m] + (own[m] - in[m]) * by;
                    if (!(slid[3] > 1e-6f)) continue;
                    std::memcpy(t, slid, sizeof slid);
                    found = true;
                }
            }
        }
    }
}

constexpr std::uint32_t kPoseHead = 32;  // words ahead of the light rows (soldier_mesh.hpp)

// A person the card shapes: the bones' places in the picture before.
void tween_find_pose(const TweenPart &p, const std::uint32_t *words, std::uint32_t chunk, std::uint32_t at) {
    TweenFinder &g = g_finder;
    TweenKnown known{p, words};
    const TweenSight *cam = p.camera >= 0 && static_cast<std::size_t>(p.camera) < g.now.cameras.size() ? &g.now.cameras[static_cast<std::size_t>(p.camera)] : nullptr;
    if (cam && !cam->good) cam = nullptr;
    if (!cam) g.owner = nullptr;
    const std::uint32_t skip = kPoseHead + words[28] * 4;
    if (float here[4]; skip + 16 <= p.vcount) {
        std::memcpy(here, words + skip + 12, 16);
        if (here[3] > 1e-6f) known.at[0] = here[0] / here[3], known.at[1] = here[1] / here[3], known.at[2] = here[3];
    }
    if (cam && skip + 16 <= p.vcount) {
        const std::uint32_t rows = (p.vcount - skip) / 4;
        float here[4], guess[4];
        std::memcpy(here, words + skip + 12, 16);  // the first bone's place
        tween_back(cam->back, here, guess);
        const float gx = guess[0] / guess[3], gy = guess[1] / guess[3], units = guess[3] / static_cast<float>(cam->pixels), deep = 1.0f / static_cast<float>(cam->length);
        const auto apart = [&](const TweenKnown &b) {  // units
            if (b.taken || b.part.key != p.key || !b.part.pose || !(b.at[2] > 0) || !(guess[3] > 1e-6f)) return 1e9f;
            const float dx = (b.at[0] - gx) * units, dy = (b.at[1] - gy) * units, dz = (b.at[2] - guess[3]) * deep;
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        std::int32_t best = -1;
        float far = 1e9f;
        if (g.expected < static_cast<std::int32_t>(g.before.parts.size())) {
            far = apart(g.before.parts[static_cast<std::size_t>(g.expected)]);
            if (far < 40.0f) best = g.expected;
            else far = 1e9f;
        }
        // (Soldiers stand 60 units apart, march 10 to 25 in a frame, and are not drawn in the same order each time: the nearest it is.)
        if (far > 5.0f && !g.before.heads.empty()) {
            for (std::int32_t j = g.before.heads[p.key >> 52]; j >= 0; j = g.before.parts[static_cast<std::size_t>(j)].next) {
                const float d = apart(g.before.parts[static_cast<std::size_t>(j)]);
                if (d < 40.0f && d < far) far = d, best = j;  // (further, and it is his neighbour)
            }
        }
        g.owner = best >= 0 ? p.owner : nullptr;
        const std::uint32_t *was = nullptr;
        if (best >= 0) {
            g.before.parts[static_cast<std::size_t>(best)].taken = true;
            g.in_order += best == g.expected;
            g.expected = best + 1;
            was = g.before.parts[static_cast<std::size_t>(best)].words;
            ++g.people;
        } else {
            ++g.stand;
        }
        const auto to = static_cast<std::uint32_t>(g.from.size() / 4);
        g.from.resize(g.from.size() + static_cast<std::size_t>(rows) * 4);
        float *f = g.from.data() + static_cast<std::size_t>(to) * 4;
        if (was) {
            std::memcpy(f, was + skip, static_cast<std::size_t>(rows) * 16);
        } else {
            for (std::uint32_t r = 0; r < rows; ++r) {
                float row[4];
                std::memcpy(row, words + skip + r * 4, 16);
                tween_back(cam->back, row, f + static_cast<std::size_t>(r) * 4);
            }
        }
        for (std::uint32_t r = 0; r < rows; r += 64) g.moves.push_back({chunk, at + skip + r * 4, to + r, std::min(rows - r, 64u) | 2u << 8});
    }
    g.now.parts.push_back(known);
}

// Everything `bin`'s batch is given, or what has come of it so far. Its strips are in their places by now.
void tween_match(const BinJob &bin) {
    TweenFinder &g = g_finder;
    const auto began = std::chrono::steady_clock::now();
    TweenNotes &notes = *bin.tween;
    for (const TweenCamera &c : notes.cameras) tween_camera(c);
    const bool raster = !bin.hw;
    if (raster) {
        g.place.resize(static_cast<std::size_t>(bin.vcount) * 2);
        for (std::uint32_t i = 0; i < bin.vcount; ++i) std::memcpy(&g.place[static_cast<std::size_t>(i) * 2], bin.verts + static_cast<std::size_t>(i) * kVertexWords, 8);
    }
    const std::size_t moves = g.moves.size();
    std::uint32_t rec = 0;  // the first of the part's primitives (they come in the parts' order)
    for (const TweenPart &p : notes.parts) {
        const std::uint32_t *words = bin.verts + static_cast<std::size_t>(p.vat) * kVertexWords;
        const std::uint32_t at = bin.vchunk_offset + p.vat * kVertexWords;
        g.corners += p.pose ? 0 : p.vcount;
        if (p.pose) {
            tween_find_pose(p, words, bin.vchunk, at);
            continue;
        }
        TweenKnown known{p, words};
        const TweenSight *const cam = p.camera >= 0 && static_cast<std::size_t>(p.camera) < g.now.cameras.size() ? &g.now.cameras[static_cast<std::size_t>(p.camera)] : nullptr;
        if ((p.camera >= 0 && !(cam && cam->good)) || !p.vcount) {
            g.now.parts.push_back(known);
            continue;
        }
        TweenProbe probe;
        const std::uint32_t last = p.vcount - 1;
        probe.count = p.vcount > 2 ? 3 : static_cast<int>(p.vcount);
        probe.index[0] = 0, probe.index[1] = p.vcount > 2 ? p.vcount / 2 : last, probe.index[2] = last;
        for (int i = 0; i < probe.count; ++i) probe.at[i] = tween_corner(words + static_cast<std::size_t>(probe.index[i]) * kVertexWords, p);
        // Q is one over the distance for most; bodies and weapons that come as strips, and the sky, have something else there. Then
        // the depth tells how far they are, and they go straight over the screen.
        bool by_q = p.depth;
        if (cam && by_q)
            for (int i = 0; i < probe.count && by_q; ++i) {
                const float w = probe.at[i].w, z = tween_deep(*cam, probe.at[i].z);
                by_q = w > 0 && std::fabs(w - z) < 0.04f * w + 2.0f * w * w / static_cast<float>(cam->b);
            }
        const bool by_z = cam && !by_q;
        probe.by_q = by_q;
        known.by_q = by_q;
        probe.guessed = cam != nullptr;
        for (int i = 0; i < probe.count; ++i) {
            TweenCorner &c = probe.at[i];
            if (by_z) c.deep = tween_deep(*cam, c.z);
            else c.deep = c.w;
            if (!probe.guessed) continue;
            float full[4], to[4];
            full[0] = c.x * c.deep, full[1] = c.y * c.deep, full[2] = c.z * c.deep, full[3] = c.deep;
            tween_back(cam->back, full, to);
            if (!(c.deep > 0) || !(to[3] > 1e-6f)) probe.guessed = false;  // (no telling which it was; the camera has the rest of it)
            else probe.guess[i][0] = to[0] / to[3], probe.guess[i][1] = to[1] / to[3];
        }
        if (p.textured && (p.vcount == 2 || p.vcount == 4)) {  // each corner in a corner of a rectangle of the texture: a spark, smoke, a sign. Many of them look the same
            float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f}, uv[4][2];
            for (std::uint32_t i = 0; i < p.vcount; ++i) {
                const TweenCorner c = tween_corner(words + static_cast<std::size_t>(i) * kVertexWords, p);
                uv[i][0] = c.s * c.w, uv[i][1] = c.t * c.w;
                for (int a = 0; a < 2; ++a) lo[a] = std::min(lo[a], uv[i][a]), hi[a] = std::max(hi[a], uv[i][a]);
            }
            probe.tile = true;
            for (std::uint32_t i = 0; i < p.vcount; ++i)
                for (int a = 0; a < 2; ++a)
                    if (const float e = (hi[a] - lo[a]) * 0.02f; uv[i][a] > lo[a] + e && uv[i][a] < hi[a] - e) probe.tile = false;
        }
        // The scenery stands: what is further away than this is another piece with the same picture on it. People move, and what
        // followed the same part as last time is the same one, however far it went.
        const float unit = cam && probe.guessed ? static_cast<float>(cam->pixels) / probe.at[1 % probe.count].deep : 0.2f;  // dots
        const float near = !cam ? 2.0f : !p.people ? 0.6f : 3.0f, reach = !cam ? 24.0f : !p.people ? 3.0f : std::clamp(40.0f * unit, 3.0f, 60.0f);
        bool sure = p.owner && p.owner == g.owner;
        if (cam && p.people && !sure && !g.before.heads.empty()) {  // or there is only one of it on the field
            int alike = 0;
            for (std::int32_t j = g.before.heads[p.key >> 52]; j >= 0 && alike < 3; j = g.before.parts[static_cast<std::size_t>(j)].next) alike += g.before.parts[static_cast<std::size_t>(j)].part.key == p.key;
            sure = alike < 3;
        }
        // (Soldiers stand 60 units apart: further than 40, and it is a neighbour's.)
        const float reach_next = !cam ? 60.0f : !p.people ? 3.0f : probe.tile ? 40.0f : sure ? std::clamp(300.0f * unit, 20.0f, 640.0f) : std::clamp(40.0f * unit, 3.0f, 60.0f);
        std::int32_t best = -1;
        float far = 1e9f;
        bool with = false;   // it goes along with the part before it
        const auto count = static_cast<std::int32_t>(g.before.parts.size());
        if (g.expected < count) {
            far = tween_apart(p, probe, g.before.parts[static_cast<std::size_t>(g.expected)]);
            if (far < reach_next) best = g.expected;
            else far = 1e9f;
            if (best >= 0 && !cam) {
                const TweenKnown &b = g.before.parts[static_cast<std::size_t>(best)];
                const TweenCorner d = tween_corner(b.words, b.part);
                with = std::fabs(probe.at[0].x - d.x - g.along[0]) < 1.5f && std::fabs(probe.at[0].y - d.y - g.along[1]) < 1.5f;
            }
        }
        if (far > near && !with && !g.before.heads.empty()) {
            // (one behind the other, the two sides of a spear's shaft look the same: only a much better fit is a better one)
            const float next = best >= 0 && !probe.tile ? 0.5f * far : 1e9f;
            int tries = 0;
            const int most = cam && !p.people && probe.guessed ? 8 : 300;  // (the scenery stands anyway)
            for (std::int32_t j = g.before.heads[p.key >> 52]; j >= 0 && tries < most; j = g.before.parts[static_cast<std::size_t>(j)].next, ++tries) {
                if (j == g.expected) continue;
                const float d = tween_apart(p, probe, g.before.parts[static_cast<std::size_t>(j)]);
                if (d < reach && d < next && d + 2.0f < far) far = d, best = j;
            }
        }
        const std::uint32_t *was = nullptr;
        const TweenPart *was_part = nullptr;
        bool moves_on = true;
        if (best >= 0) {
            TweenKnown &b = g.before.parts[static_cast<std::size_t>(best)];
            b.taken = true;
            g.in_order += best == g.expected;
            g.expected = best + 1;
            g.owner = p.owner;
            const TweenCorner d = tween_corner(b.words, b.part);
            known.went[0] = probe.at[0].x - d.x, known.went[1] = probe.at[0].y - d.y;
            if (!cam) g.along[0] = known.went[0], g.along[1] = known.went[1];
            // Flat things (menus, gauges): one that was already on its way moves on; one that jumps from rest is only shown at its new place.
            if (!cam && far > 3.0f && (std::fabs(known.went[0] - b.went[0]) > 2.0f + 0.6f * std::fabs(known.went[0]) || std::fabs(known.went[1] - b.went[1]) > 2.0f + 0.6f * std::fabs(known.went[1]))) moves_on = false;
            // (what stands goes by the camera alone: neighbours that share an edge share its way, too)
            if (moves_on && !(cam && !p.people && probe.guessed && far < 0.75f)) was = b.words, was_part = &b.part;
        } else if (g.expected < count && g.before.parts[static_cast<std::size_t>(g.expected)].part.key == p.key) {
            ++g.expected;  // it was this one's turn: the next has its own
            g.owner = nullptr;
        }
        if (moves_on && (was || cam)) {
            const auto to = static_cast<std::uint32_t>(g.from.size() / 4);
            g.from.resize(g.from.size() + static_cast<std::size_t>(p.vcount) * 4);
            float *f = g.from.data() + static_cast<std::size_t>(to) * 4;
            const float ox = static_cast<float>(p.offset & 0xFFFFu) * 0.0625f, oy = static_cast<float>(p.offset >> 16) * 0.0625f;
            bool same = was != nullptr, hems = false;
            if (!was && by_z) {
                for (std::uint32_t i = 0; i < p.vcount; ++i) {
                    const TweenCorner c = tween_corner(words + static_cast<std::size_t>(i) * kVertexWords, p);
                    const float w = tween_deep(*cam, c.z), full[4] = {c.x * w, c.y * w, c.z * w, w};
                    float *t = f + static_cast<std::size_t>(i) * 4, to4[4];
                    tween_back(cam->back, full, to4);
                    if (!(to4[3] > 1e-6f)) {
                        t[0] = t[1] = t[2] = t[3] = 0;
                        continue;
                    }
                    t[0] = to4[0] / to4[3] - ox, t[1] = to4[1] / to4[3] - oy, t[2] = std::max(to4[2] / to4[3], 0.0f), t[3] = 1.0f;
                    if (raster) g.place[static_cast<std::size_t>(p.vat + i) * 2] = t[0], g.place[static_cast<std::size_t>(p.vat + i) * 2 + 1] = t[1];
                }
            } else if (!was) {  // most of a picture: the scenery, by the camera
                const __m128 aside = _mm_set_ps(0, 0, oy, ox), one = _mm_set1_ps(1.0f);
                for (std::uint32_t i = 0; i < p.vcount; ++i) {
                    const std::uint32_t *v = words + static_cast<std::size_t>(i) * kVertexWords;
                    float z = static_cast<float>(v[2]);
                    if (g_native) z *= 0.0625f;
                    else if (v[7] & 0x8000u && v[2] < 0x10000u && !p.people) z += static_cast<float>(v[7] >> 8 & 15u) * 0.0625f;
                    const __m128 w = _mm_div_ps(one, _mm_set1_ps(u2f(v[6])));
                    const __m128 here = _mm_mul_ps(_mm_add_ps(_mm_set_ps(1.0f, z, u2f(v[1]), u2f(v[0])), aside), w);
                    __m128 to4 = _mm_mul_ps(_mm_shuffle_ps(here, here, 0x00), cam->rows[0]);
                    to4 = _mm_add_ps(to4, _mm_mul_ps(_mm_shuffle_ps(here, here, 0x55), cam->rows[1]));
                    to4 = _mm_add_ps(to4, _mm_mul_ps(_mm_shuffle_ps(here, here, 0xAA), cam->rows[2]));
                    to4 = _mm_add_ps(to4, _mm_mul_ps(_mm_shuffle_ps(here, here, 0xFF), cam->rows[3]));
                    const __m128 tw = _mm_shuffle_ps(to4, to4, 0xFF);
                    if (!(_mm_cvtss_f32(_mm_min_ps(tw, w)) > 1e-6f)) {  // behind the camera: this corner stays (w of 0: kTweenShader)
                        _mm_storeu_ps(f + static_cast<std::size_t>(i) * 4, _mm_setzero_ps());
                        continue;
                    }
                    to4 = _mm_sub_ps(to4, _mm_mul_ps(aside, tw));
                    _mm_storeu_ps(f + static_cast<std::size_t>(i) * 4, to4);
                    hems = hems || ((raster || p.hem) && tween_side(u2f(v[0]), u2f(v[1])));
                    if (raster) _mm_storel_pi(reinterpret_cast<__m64 *>(&g.place[static_cast<std::size_t>(p.vat + i) * 2]), _mm_div_ps(to4, tw));
                }
            } else for (std::uint32_t i = 0; i < p.vcount; ++i) {
                float *t = f + static_cast<std::size_t>(i) * 4;
                const std::uint32_t *v = words + static_cast<std::size_t>(i) * kVertexWords;
                TweenCorner c = tween_corner(v, p);
                const std::uint32_t *b = was + static_cast<std::size_t>(i) * kVertexWords;
                TweenCorner d = tween_corner(b, *was_part);
                if (!by_q) c.w = d.w = 1.0f;
                tween_full(d, t);
                same = same && v[0] == b[0] && v[1] == b[1] && v[2] == b[2];
                if (!(c.w > 0) || !(t[3] > 1e-6f)) {
                    t[0] = t[1] = t[2] = t[3] = 0;
                    continue;
                }
                t[0] -= ox * t[3], t[1] -= oy * t[3];
                if (raster) g.place[static_cast<std::size_t>(p.vat + i) * 2] = t[0] / t[3], g.place[static_cast<std::size_t>(p.vat + i) * 2 + 1] = t[1] / t[3];
            }
            if (hems && p.vcount <= 400) {
                if (raster) {
                    while (rec < bin.prims && bin.recs[static_cast<std::size_t>(rec) * kPrimWords + 4] < p.vat) ++rec;
                    std::uint32_t end = rec;
                    while (end < bin.prims && bin.recs[static_cast<std::size_t>(end) * kPrimWords + 4] < p.vat + p.vcount) ++end;
                    tween_hem(words, p.vcount, f, bin.recs + static_cast<std::size_t>(rec) * kPrimWords + 4, kPrimWords, end - rec, p.vat);
                } else {
                    tween_hem(words, p.vcount, f, bin.recs + p.tri, 1, p.tris, p.vat);
                }
                for (std::uint32_t i = 0; raster && i < p.vcount; ++i)
                    if (const float *t = f + static_cast<std::size_t>(i) * 4; t[3] > 0) g.place[static_cast<std::size_t>(p.vat + i) * 2] = t[0] / t[3], g.place[static_cast<std::size_t>(p.vat + i) * 2 + 1] = t[1] / t[3];
            }
            if (same) {
                g.from.resize(static_cast<std::size_t>(to) * 4);
                ++g.still;
                if (raster)
                    for (std::uint32_t i = 0; i < p.vcount; ++i) std::memcpy(&g.place[static_cast<std::size_t>(p.vat + i) * 2], words + static_cast<std::size_t>(i) * kVertexWords, 8);
            } else {
                ++(was ? g.again : g.stand);
                const std::uint32_t kind = (by_q ? 0u : 1u) | (raster ? 4u : 0u);  // (4: a depth may have finer steps)
                for (std::uint32_t i = 0; i < p.vcount; i += 64) g.moves.push_back({bin.vchunk, at + i * kVertexWords, to + i, std::min(p.vcount - i, 64u) | kind << 8});
            }
        } else {
            ++g.lost;
        }
        g.now.parts.push_back(known);
    }
    if (raster) {
        if (g.moves.size() != moves) {
            for (std::uint32_t i = 0; i < bin.prims; i += 64)
                g.remakes.push_back({bin.chunk, bin.chunk_offset + i * kPrimWords, bin.vchunk, bin.vchunk_offset, bin.setup, std::min(bin.prims - i, 64u)});
        } else {
            g.place.clear();
        }
    }
    const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    g.ms += took, g.spent += took;
}

// The tiles a primitive can touch on its way: those its two places and all between them lie in. False: it stands (add_spans).
bool tween_spans(const BinJob &bin, const std::uint32_t *rec, SpanList &out) {
    TweenFinder &g = g_finder;
    if (g.place.empty()) return false;
    const std::uint32_t kind = prim_kind(rec), v = rec[4], n = kind == 0 ? 3 : kind == 3 ? 1 : 2;
    double x[6], y[6];
    bool stands = true;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t *w = bin.verts + static_cast<std::size_t>(v + i) * kVertexWords;
        const float *p = &g.place[static_cast<std::size_t>(v + i) * 2];
        const float ax = u2f(w[0]), ay = u2f(w[1]);
        x[i] = ax, y[i] = ay, x[n + i] = p[0], y[n + i] = p[1];
        stands = stands && ax == p[0] && ay == p[1];
    }
    if (stands) return false;
    if (kind == 1) {  // a sprite has two more corners
        x[4] = x[0], y[4] = y[1], x[5] = x[2], y[5] = y[3];
    }
    const std::uint32_t all = kind == 1 ? 6 : 2 * n;
    double lo[2] = {1e30, 1e30}, hi[2] = {-1e30, -1e30};
    for (std::uint32_t i = 0; i < all; ++i) lo[0] = std::min(lo[0], x[i]), lo[1] = std::min(lo[1], y[i]), hi[0] = std::max(hi[0], x[i]), hi[1] = std::max(hi[1], y[i]);
    const int *box = bin.tween->box;
    const double more = kind == 2 ? 2.0 : 0.125;
    const double x0 = std::max<double>(lo[0] - more, box[0]), y0 = std::max<double>(lo[1] - more, box[1]), x1 = std::min<double>(hi[0] + more, box[2] + 1), y1 = std::min<double>(hi[1] + more, box[3] + 1);
    if (!(x0 < x1) || !(y0 < y1)) return true;
    const double samples = bin.samples > 0 ? bin.samples : g_scale, aside = bin.samples > 0 ? 2.0 : 0.0, tile = 16.0 / samples;
    const auto of = [&](double p, double a) { return std::max(0, static_cast<int>((p * samples + a) / 16.0)); };
    const int tx0 = of(x0, -aside), tx1 = of(x1, aside), ty0 = of(y0, -aside), ty1 = of(y1, aside);
    Span *to = out.room(static_cast<std::size_t>(ty1 - ty0 + 1));
    for (int ty = ty0; ty <= ty1; ++ty) {
        int from = tx0, until = tx1;
        if (kind == 0 && tx1 - tx0 >= 2) {  // a row's share of everything between the corners
            const double top = ty * tile - 1.0 - aside, bottom = (ty + 1) * tile + 1.0 + aside;
            double left = 1e30, right = -1e30;
            for (std::uint32_t i = 0; i < 6; ++i) {
                if (y[i] >= top && y[i] <= bottom) left = std::min(left, x[i]), right = std::max(right, x[i]);
                for (std::uint32_t j = i + 1; j < 6; ++j) {
                    const double dy = y[j] - y[i];
                    if (dy == 0.0) continue;
                    for (const double at : {top, bottom})
                        if (const double k = (at - y[i]) / dy; k >= 0.0 && k <= 1.0) left = std::min(left, x[i] + (x[j] - x[i]) * k), right = std::max(right, x[i] + (x[j] - x[i]) * k);
                }
            }
            if (left > right) continue;
            from = std::max(tx0, of(std::max(left - 1.0, 0.0), -aside)), until = std::min(tx1, of(std::min(std::max(right + 1.0, 0.0), 4096.0), aside));
            if (from > until) continue;
        }
        *to++ = {static_cast<std::int16_t>(ty), static_cast<std::int16_t>(from), static_cast<std::int16_t>(until)};
    }
    out.commit(to);
    return true;
}

// A picture's job has all its batches: what was found goes with it.
void tween_take(Job &job) {
    TweenFinder &g = g_finder;
    job.from.swap(g.from), job.moves.swap(g.moves), job.remakes.swap(g.remakes);
    g.from.clear(), g.moves.clear(), g.remakes.clear();
    job.uses.fetch_add(1);
    g.now.jobs.push_back(&job);
    if (!job.ends) return;
    TweenPicture &n = g.now;
    n.heads.assign(kTweenHeads, -1);
    for (auto i = static_cast<std::int32_t>(n.parts.size()); i-- > 0;) {
        TweenKnown &k = n.parts[static_cast<std::size_t>(i)];
        std::int32_t &head = n.heads[k.part.key >> 52];
        k.next = head, head = i;
    }
    std::swap(g.before, g.now);
    g.now.clear();
    g.expected = 0;
    ++g.pictures;
    g.slow = std::exchange(g.spent, 0.0) > kTweenMost ? g.slow + 1 : 0;
    if (g.slow >= 14) g.slow = 0, g_tween_rest.store(60, std::memory_order_relaxed);
    if (tween_options().log && g.pictures % 120 == 0) {
        const double by = 1.0 / 120;
        std::fprintf(stderr, "[tween] a picture: %.0f people and %.0f parts found again (%.0f in order), %.0f taken as standing, %.0f not found, %.0f still; %.0f corners, %.2f ms\n", g.people * by, g.again * by, g.in_order * by,
                     g.stand * by, g.lost * by, g.still * by, g.corners * by, g.ms * by);
        g.people = g.again = g.in_order = g.stand = g.lost = g.still = g.corners = 0, g.ms = 0;
    }
}
void tween_forget() {
    g_finder.now.clear(), g_finder.before.clear();
    g_finder.from.clear(), g_finder.moves.clear(), g_finder.remakes.clear();
    g_finder.expected = 0;
}

// ---- Moving them (the graphics card)

constexpr const char *kTweenShader = R"(
struct Way { t: f32, scale: f32, moves: u32, move_count: u32, starts: u32, remakes: u32, remake_count: u32, unused: u32 };
@group(0) @binding(0) var<uniform> way: Way;
@group(0) @binding(1) var<storage, read> sent: array<u32>;         // a picture's data as the game has them, and behind them where things were
@group(0) @binding(2) var<storage, read_write> data: array<u32>;   // those the picture is drawn from

const VERTEX_WORDS: u32 = 8u;
const PRIM_WORDS: u32 = 7u;
const SETUP_WORDS: u32 = 25u;

fn f(i: u32) -> f32 { return bitcast<f32>(sent[i]); }
fn put(i: u32, v: f32) { data[i] = bitcast<u32>(v); }

@compute @workgroup_size(64)
fn move_corners(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_index) k: u32) {
    let index = wid.x + wid.y * 1024u;
    if (index >= way.move_count) { return; }
    let m = way.moves + index * 4u;
    let head = sent[m + 2u];
    if (k >= (head & 0xFFu)) { return; }
    let kind = head >> 8u;
    let b = way.starts + (sent[m + 1u] + k) * 4u;
    let was = vec4<f32>(f(b), f(b + 1u), f(b + 2u), f(b + 3u));
    if ((kind & 2u) != 0u) {   // a bone's row
        let d = sent[m] + k * 4u;
        let here = was + (vec4<f32>(f(d), f(d + 1u), f(d + 2u), f(d + 3u)) - was) * way.t;
        for (var i = 0u; i < 4u; i++) { put(d + i, here[i]); }
        return;
    }
    if (was.w == 0.0) { return; }
    let d = sent[m] + k * VERTEX_WORDS;
    let tail = sent[d + 7u];
    let fine = (kind & 4u) != 0u && (tail & 0x8000u) != 0u && sent[d + 2u] < 0x10000u;   // sixteenths of a step (gpu.cpp "Finer depth")
    let deep = (kind & 1u) == 0u;
    let w = select(1.0, 1.0 / f(d + 6u), deep);
    let z = f32(sent[d + 2u]) + select(0.0, f32((tail >> 8u) & 15u) * 0.0625, fine);
    let here = was + (vec4<f32>(f(d) * w, f(d + 1u) * w, z * w, w) - was) * way.t;
    let q = 1.0 / here.w;
    put(d, floor(here.x * q * 16.0 + 0.5) * 0.0625);
    put(d + 1u, floor(here.y * q * 16.0 + 0.5) * 0.0625);
    if (fine) {
        let steps = u32(clamp(here.z * q * 16.0 + 0.5, 0.0, 1048575.0));
        data[d + 2u] = steps >> 4u;
        data[d + 7u] = (tail & 0xFFFFF0FFu) | ((steps & 15u) << 8u);
    } else {
        data[d + 2u] = u32(max(here.z * q + 0.5, 0.0));
    }
    if (deep) {
        put(d + 4u, f(d + 4u) * w * q);
        put(d + 5u, f(d + 5u) * w * q);
        put(d + 6u, q);
    }
}

fn inclusive(a: vec2<f32>, b: vec2<f32>, turn: f32) -> bool {
    let gx = (a.y - b.y) * turn;
    let gy = (b.x - a.x) * turn;
    return gx > 0.0 || (gx == 0.0 && gy > 0.0);
}
fn first(lo: vec2<f32>) -> vec2<f32> { return floor(ceil(lo * way.scale) / way.scale); }

// The records of primitives whose corners have moved: gpu.cpp triangle_prim() and draw() again.
@compute @workgroup_size(64)
fn remake(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_index) k: u32) {
    let index = wid.x + wid.y * 1024u;
    if (index >= way.remake_count) { return; }
    let m = way.remakes + index * 4u;
    if (k >= sent[m + 3u]) { return; }
    let rec = sent[m] + k * PRIM_WORDS;
    let head = data[rec];
    let kind = (head >> 16u) & 3u;
    if (kind == 3u) { return; }
    let v = sent[m + 1u] + data[rec + 4u] * VERTEX_WORDS;
    let setup = sent[m + 2u] + (head & 0xFFFFu) * SETUP_WORDS;
    let a = vec2<f32>(bitcast<f32>(data[v]), bitcast<f32>(data[v + 1u]));
    let b = vec2<f32>(bitcast<f32>(data[v + 8u]), bitcast<f32>(data[v + 9u]));
    var lo = min(a, b);
    var hi = max(a, b);
    var none = false;
    if (kind == 0u) {
        let c = vec2<f32>(bitcast<f32>(data[v + 16u]), bitcast<f32>(data[v + 17u]));
        let area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
        none = area == 0.0;
        lo = first(min(lo, c));
        hi = ceil(max(hi, c)) - 1.0;
        let turn = select(-1.0, 1.0, area > 0.0);
        data[rec] = (head & 0xFFE3FFFFu) | select(0u, 0x40000u, inclusive(b, c, turn)) | select(0u, 0x80000u, inclusive(c, a, turn)) | select(0u, 0x100000u, inclusive(a, b, turn));
        put(rec + 3u, select(1.0 / area, 0.0, none));
        put(rec + 5u, f32(i32(data[v + 10u] - data[v + 2u])));
        put(rec + 6u, f32(i32(data[v + 18u] - data[v + 2u])));
    } else if (kind == 1u) {
        lo = ceil(lo);
        hi = ceil(hi) - 1.0;
        put(rec + 5u, b.x - a.x);
        put(rec + 6u, b.y - a.y);
    } else {
        lo = floor(lo) - 1.0;
        hi = ceil(hi) + 1.0;
        data[rec + 5u] = u32(max(abs(b.x - a.x), abs(b.y - a.y)));
        put(rec + 6u, f32(i32(data[v + 10u] - data[v + 2u])));
    }
    let sx = data[setup + 10u];
    let sy = data[setup + 11u];
    let from_ = max(vec2<i32>(clamp(lo, vec2<f32>(-4096.0), vec2<f32>(8192.0))), vec2<i32>(i32(sx & 0xFFFFu), i32(sy & 0xFFFFu)));
    let upto = min(vec2<i32>(clamp(hi, vec2<f32>(-4096.0), vec2<f32>(8192.0))), min(vec2<i32>(i32(sx >> 16u), i32(sy >> 16u)), vec2<i32>(2047)));
    if (none || any(from_ > upto)) {
        data[rec + 1u] = 0x00010001u;
        data[rec + 2u] = 0u;
    } else {
        data[rec + 1u] = u32(from_.x) | (u32(from_.y) << 16u);
        data[rec + 2u] = u32(upto.x) | (u32(upto.y) << 16u);
    }
}
)";

struct TweenStore {
    WGPUBuffer buffer = nullptr;
    std::uint64_t size = 0;
    WGPUBindGroup group = nullptr;
    std::uint64_t edition = 0;  // g_data_edition when the group was made
};
WGPUBindGroupLayout g_tween_layout = nullptr;
WGPUComputePipeline g_tween_move = nullptr, g_tween_remake = nullptr;
WGPUBuffer g_tween_way = nullptr;
std::atomic<int> g_tween_state{0};  // 0 not made, 1 ready, -1 not possible

void tween_init() {
    if (g_tween_state) return;
    g_tween_state = -1;
    WGPUBindGroupLayoutEntry e[3] = {WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT, WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT};
    for (std::uint32_t i = 0; i < 3; ++i) {
        e[i].binding = i, e[i].visibility = WGPUShaderStage_Compute;
        e[i].buffer.type = !i ? WGPUBufferBindingType_Uniform : i == 1 ? WGPUBufferBindingType_ReadOnlyStorage : WGPUBufferBindingType_Storage;
    }
    WGPUBindGroupLayoutDescriptor ld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    ld.entryCount = 3, ld.entries = e;
    g_tween_layout = wgpuDeviceCreateBindGroupLayout(g_device, &ld);
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1, pld.bindGroupLayouts = &g_tween_layout;
    WGPUPipelineLayout layout = wgpuDeviceCreatePipelineLayout(g_device, &pld);
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    static std::string code = kTweenShader;
    if (g_native) {  // (a depth has four more bits: vertex_words)
        const auto put = [](const std::string &from, const std::string &to) {
            const std::size_t at = code.find(from);
            if (at != std::string::npos) code.replace(at, from.size(), to);
            else std::fprintf(stderr, "[native] kTweenShader has changed: %s\n", from.c_str());
        };
        put("let z = f32(sent[d + 2u]) + select(0.0, f32((tail >> 8u) & 15u) * 0.0625, fine);", "let z = f32(sent[d + 2u]) * 0.0625;");
        put("data[d + 2u] = u32(max(here.z * q + 0.5, 0.0));", "data[d + 2u] = u32(clamp(here.z * q * 16.0 + 0.5, 0.0, 268435455.0));");
    }
    source.code = view(code.c_str());
    WGPUShaderModuleDescriptor md = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    md.nextInChain = &source.chain;
    WGPUShaderModule module = new_module(md);
    if (!module) return;
    compute_later(g_tween_move, layout, module, "move_corners");
    compute_later(g_tween_remake, layout, module, "remake");
    g_tween_way = make_buffer(32, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    shaders_after([module, layout] {
        wgpuShaderModuleRelease(module), wgpuPipelineLayoutRelease(layout);
        g_tween_state = g_tween_move && g_tween_remake ? 1 : -1;
    });
}

// A picture's job goes to the card for the first time: its data into a buffer of its own, from which they are copied for each moment.
void tween_store(Job &job, const std::vector<std::uint32_t> &chunks, const std::vector<std::uint32_t> &vchunks) {
    job.laid = true;
    std::uint64_t words = job.words;
    job.from_at = static_cast<std::uint32_t>(words), words += job.from.size();
    job.moves_at = static_cast<std::uint32_t>(words), words += job.moves.size() * 4;
    job.remakes_at = static_cast<std::uint32_t>(words), words += job.remakes.size() * 4;
    job.move_count = static_cast<std::uint32_t>(job.moves.size()), job.remake_count = static_cast<std::uint32_t>(job.remakes.size());
    static std::vector<std::uint32_t> lists;
    lists.clear();
    for (const TweenMove &m : job.moves) lists.insert(lists.end(), {vchunks[m.chunk] + m.at, m.from, m.head, 0u});
    for (const TweenRecords &r : job.remakes) lists.insert(lists.end(), {chunks[r.chunk] + r.at, vchunks[r.vchunk] + r.vat, r.setup, r.count});
    const std::uint64_t bytes = std::max<std::uint64_t>(words * 4, 16);
    TweenStore *s = nullptr;
    std::unique_lock<std::mutex> lock(g_pool_mutex);
    for (std::size_t i = 0; i < g_tween_stores.size() && !s; ++i)
        if (g_tween_stores[i]->size >= bytes || i + 1 == g_tween_stores.size()) s = g_tween_stores[i], g_tween_stores.erase(g_tween_stores.begin() + static_cast<std::ptrdiff_t>(i));
    lock.unlock();
    if (!s) s = new TweenStore;
    if (s->size < bytes) {
        if (s->group) wgpuBindGroupRelease(s->group);
        if (s->buffer) wgpuBufferRelease(s->buffer);
        s->group = nullptr;
        s->size = (bytes + bytes / 2 + (1u << 20)) & ~0xFFFFull;
        s->buffer = make_buffer(s->size, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc);
    }
    job.store = s;
    std::uint64_t at = 0;
    const auto write = [&](const void *data, std::size_t count) {
        if (count) wgpuQueueWriteBuffer(g_queue, s->buffer, at, data, count * 4);
        at += count * 4;
    };
    write(job.arena.data(), job.arena.size());
    for (const PrimChunk *chunk : job.chunks) write(chunk->words.get(), chunk->used);
    for (const PrimChunk *chunk : job.vchunks) write(chunk->words.get(), chunk->used);
    write(job.tail.data(), job.tail.size());
    write(job.from.data(), job.from.size());
    write(lists.data(), lists.size());
}

float g_tween_t = 1.0f;       // the moment being drawn
bool g_tween_again = false;   // this picture has been drawn before, for another one

// Ahead of a job's commands: its data for this moment.
void tween_place(WGPUCommandEncoder enc, Job &job) {
    if (job.words) wgpuCommandEncoderCopyBufferToBuffer(enc, job.store->buffer, 0, g_data, 0, job.words * 4);
    if (g_tween_t >= 1.0f || (!job.move_count && !job.remake_count) || g_tween_state != 1) return;
    TweenStore &s = *job.store;
    if (!s.group || s.edition != g_data_edition) {
        s.edition = g_data_edition;
        if (s.group) wgpuBindGroupRelease(s.group);
        WGPUBindGroupEntry e[3] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
        const WGPUBuffer buffers[3] = {g_tween_way, s.buffer, g_data};
        for (std::uint32_t i = 0; i < 3; ++i) e[i].binding = i, e[i].buffer = buffers[i], e[i].size = i ? WGPU_WHOLE_SIZE : 32;
        WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        d.layout = g_tween_layout, d.entryCount = 3, d.entries = e;
        s.group = wgpuDeviceCreateBindGroup(g_device, &d);
    }
    const struct { float t, scale; std::uint32_t moves, move_count, starts, remakes, remake_count, unused; } way{
        g_tween_t, static_cast<float>(g_scale), job.moves_at, job.move_count, job.from_at, job.remakes_at, job.remake_count, 0};
    static_assert(sizeof way == 32);
    wgpuQueueWriteBuffer(g_queue, g_tween_way, 0, &way, sizeof way);
    WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(enc, nullptr);
    wgpuComputePassEncoderSetBindGroup(pass, 0, s.group, 0, nullptr);
    const auto run = [&](WGPUComputePipeline p, std::uint32_t n) {
        if (!n) return;
        wgpuComputePassEncoderSetPipeline(pass, p);
        wgpuComputePassEncoderDispatchWorkgroups(pass, std::min(n, 1024u), (n + 1023) / 1024, 1);
    };
    run(g_tween_move, job.move_count), run(g_tween_remake, job.remake_count);
    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
}

// The effects of a moment: the camera where it is by then, and all that goes by it.
void tween_mend(Job &job, TweenMend &m);
FxMemory g_fx_played;
struct TweenShot {
    float now[16] = {}, before[16] = {};
    std::uint64_t picture = 0;
    bool good = false;
} g_tween_shots[4];
void tween_effects(Job &job) {
    for (TweenMend &m : job.mends) {
        TweenShot &s = g_tween_shots[m.view];
        if (s.picture != job.picture) {
            std::memcpy(s.before, s.now, sizeof s.now);
            std::memcpy(s.now, m.m, sizeof s.now);
            double turned[16];
            s.good = s.picture + 4 > job.picture && tween_same_shot(s.now, s.before, turned);
            s.picture = job.picture;
        }
        tween_mend(job, m);
    }
    for (FxJob &f : job.fx) {
        TweenShot &s = g_tween_shots[f.words[19] & 3u];
        std::uint32_t words[32];
        std::memcpy(words, f.words, sizeof words);
        if (g_tween_t < 1.0f && s.good)
            for (int i = 0; i < 16; ++i) words[i] = f2u(s.before[i] + (s.now[i] - s.before[i]) * g_tween_t);
        ps2::settings::Values set = ps2::settings::get();
        set.effects = f.on;
        FxJob fresh;
        fresh.moved_count = f.moved_count;
        if (!fx_fill(fresh, words, set, g_fx_played, g_tween_t)) continue;
        // (what comes from elsewhere, and not from the camera, stays: gpu.cpp effects())
        for (const int row : {9, 29, 35, 36, 37}) std::memcpy(fresh.v[row], f.v[row], 16);
        fresh.v[9][3] = f.v[9][3], fresh.v[10][3] = f.v[10][3];
        for (int i = 0; i < 3; ++i) fresh.v[27][i] = f.v[27][i];
        fresh.v[35][3] = 0;
        fresh.v[37][3] = g_tween_again ? 1.0f : 0.0f;  // the upscaler's people: they were where they are, in the last picture shown
        std::memcpy(f.v, fresh.v, sizeof f.v);
        f.moved_on = fresh.moved_on, f.shadow_size = fresh.shadow_size;
        for (std::uint32_t i = f.hw_from; i < f.hw_to && i < job.hw.size(); ++i)
            if (job.hw[i].items && job.params[job.hw[i].skin_param][5]) std::memcpy(job.params[job.hw[i].skin_param].data() + 8, f.v, 64);
    }
}

// How wide the strips are that this moment's camera sees beyond the picture the game drew.
void tween_mend(Job &job, TweenMend &m) {
    Command &command = job.commands[m.command];
    command.leave = true;
    const TweenShot &s = g_tween_shots[m.view];
    if (g_tween_t >= 1.0f || !s.good) return;
    double here[16], back[16];
    for (int i = 0; i < 16; ++i) here[i] = s.before[i] + (static_cast<double>(s.now[i]) - s.before[i]) * g_tween_t;
    if (!tween_invert(here, back)) return;
    const double length2 = here[3] * here[3] + here[7] * here[7] + here[11] * here[11], a = (here[2] * here[3] + here[6] * here[7] + here[10] * here[11]) / length2, b = here[14] - a * here[15];
    double strip[4] = {};  // left, right, above, below
    for (const double far : {120.0, 400.0, 1500.0, 20000.0}) {
        const double w = far * std::sqrt(length2), z = a + b / w;
        for (int side = 0; side < 4; ++side)
            for (int i = 0; i <= 4; ++i) {
                const double x = side == 0 ? 0 : side == 1 ? m.w : m.w * i / 4, y = side == 2 ? 0 : side == 3 ? m.h : m.h * i / 4;
                const double p[4] = {(m.x + x) * w, (m.y + y) * w, z * w, w};
                double world[4], q[4];
                for (int c = 0; c < 4; ++c) world[c] = p[0] * back[c] + p[1] * back[4 + c] + p[2] * back[8 + c] + p[3] * back[12 + c];
                for (int c = 0; c < 4; ++c) q[c] = world[0] * s.now[c] + world[1] * s.now[4 + c] + world[2] * s.now[8 + c] + world[3] * s.now[12 + c];
                if (!(q[3] > 1e-6)) continue;
                const double qx = q[0] / q[3] - m.x, qy = q[1] / q[3] - m.y, out = side == 0 ? -qx : side == 1 ? qx - m.w : side == 2 ? -qy : qy - m.h;
                strip[side] = std::max(strip[side], out);
            }
    }
    std::uint32_t n[4];
    for (int i = 0; i < 4; ++i) n[i] = strip[i] > 0.02 ? static_cast<std::uint32_t>(std::ceil((std::min(strip[i] * 1.1, 0.4 * (i < 2 ? m.w : m.h)) + 1.0) * m.samples)) : 0u;
    if (!(n[0] | n[1] | n[2] | n[3])) return;
    auto &record = job.params[m.param];
    record[8] = n[0] | (n[1] << 16), record[9] = n[2] | (n[3] << 16);
    record[12] = f2u(m.offset[0]), record[13] = f2u(m.offset[1]), record[14] = f2u(static_cast<float>(a)), record[15] = f2u(static_cast<float>(b));
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double sum = 0;
            for (int k = 0; k < 4; ++k) sum += back[i * 4 + k] * s.before[k * 4 + j];
            record[static_cast<std::size_t>(16 + i * 4 + j)] = f2u(static_cast<float>(sum));
        }
    command.leave = false;
}

// ---- Keeping the pictures and the time (the thread that hands work to the card)

struct TweenKept {
    std::uint64_t id = 0;
    int frame_buffer = -1;
    bool whole = true, ended = false;
    std::vector<Job *> jobs;
};
struct TweenClock {
    std::deque<TweenKept> kept;
    std::uint64_t last_started = 0;
    double lag = 0, needs[120] = {}, each = 1.5e6;
    unsigned need_at = 0, frames = 0;
    double next = 0;                     // when the next picture is due (screens at a beat of their own, limits)
    int steps_of_lag = 0;
    std::atomic<int> under_way{0};       // pictures the card has not finished
    // for the log
    unsigned shown = 0, pictures = 0, late = 0;
    std::uint64_t logged = 0;
    double worst = 0;
} g_clock;

std::uint64_t tween_now() { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }

// The game changes some textures in the middle of a picture. What they were at its start is kept when it is drawn for the
// first time, and put back before it is drawn again.
void tween_memory(const TweenKept &k, bool again) {
    static WGPUBuffer keep = nullptr;
    static std::uint64_t size = 0;
    static std::vector<Range> ranges;
    if (k.jobs.empty() || k.jobs.back()->spoilt.empty()) return;
    const std::uint64_t by = static_cast<std::uint64_t>(g_scale) * g_scale;
    if (!again) {
        std::vector<Range> all = k.jobs.back()->spoilt;
        for (Range &r : all) r.lo &= ~3ull, r.hi = std::min<std::uint64_t>((r.hi + 3) & ~3ull, kMemorySize);
        std::sort(all.begin(), all.end(), [](const Range &a, const Range &b) { return a.lo < b.lo; });
        ranges.clear();
        for (const Range &r : all)
            if (!ranges.empty() && r.lo <= ranges.back().hi) ranges.back().hi = std::max(ranges.back().hi, r.hi);
            else ranges.push_back(r);
        std::uint64_t bytes = 0;
        for (const Range &r : ranges) bytes += (r.hi - r.lo) * by;
        if (bytes > size) {
            if (keep) wgpuBufferRelease(keep);
            keep = make_buffer(size = bytes + bytes / 2, WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc);
        }
    }
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
    std::uint64_t at = 0;
    for (const Range &r : ranges) {
        const std::uint64_t bytes = (r.hi - r.lo) * by;
        if (again) wgpuCommandEncoderCopyBufferToBuffer(enc, keep, at, g_vram, r.lo * by, bytes);
        else wgpuCommandEncoderCopyBufferToBuffer(enc, g_vram, r.lo * by, keep, at, bytes);
        at += bytes;
    }
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, nullptr);
    wgpuQueueSubmit(g_queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
}

// A picture kept for nothing but its traces in the emulated memory.
void tween_once(TweenKept &k) {
    const int n = k.whole && k.ended && !tween_options().still ? tween_options().forced : 0;  // (a test: does it come out the same after other moments?)
    for (int i = 1; i < n; ++i) {
        g_tween_t = static_cast<float>(i) / static_cast<float>(n), g_tween_again = i > 1;
        tween_memory(k, i > 1);
        for (Job *j : k.jobs) execute(*j);
    }
    if (n > 1) tween_memory(k, true);
    g_tween_t = 1.0f, g_tween_again = false;
    for (Job *j : k.jobs) execute(*j), tween_drop(j);
    k.jobs.clear();
}

void tween_wait(double until) {
    GpuThread &t = *g_thread;
#ifdef _WIN32
    static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
    for (;;) {
        const double left = until - static_cast<double>(tween_now());
        if (left <= 0 || t.settle.load(std::memory_order_relaxed)) return;
        if (left > 400e3) {
            const double sleep = std::min(left - 300e3, 3e6);  // (it may be asked to come to an end)
#ifdef _WIN32
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(sleep / 100);
            if (timer && SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0)) {
                WaitForSingleObject(timer, INFINITE);
                continue;
            }
#endif
            std::this_thread::sleep_for(std::chrono::nanoseconds(static_cast<std::int64_t>(sleep)));
        } else {
            _mm_pause();
        }
    }
}

void tween_picture(TweenKept &k, Job &shown, float t, bool again) {
    const std::uint64_t began = tween_now();
    g_tween_t = tween_options().still ? 1.0f : t, g_tween_again = again;
    tween_memory(k, again);
    for (Job *j : k.jobs) execute(*j);
    g_tween_t = 1.0f, g_tween_again = false;
    const std::uint64_t screen = g_screen_ns.load();
    g_clock.under_way.fetch_add(1);
    g_tween_shown = t;
    execute(shown);
    g_tween_shown = 1.0f;
    WGPUQueueWorkDoneCallbackInfo cb = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void *, void *) { g_clock.under_way.fetch_sub(1); };
    wgpuQueueOnSubmittedWorkDone(g_queue, cb);
    const double took = static_cast<double>(tween_now() - began) - static_cast<double>(g_screen_ns.load() - screen);
    g_clock.each += (std::clamp(took, 1e5, 2e7) - g_clock.each) * 0.05;
    ++g_clock.shown, g_shown_pictures.fetch_add(1);
}

// The same picture once more: nothing in it moves (a page of a menu, a film), and the rate asked for is kept all the same.
void tween_same(Job &shown) {
    g_clock.under_way.fetch_add(1);
    execute(shown);
    WGPUQueueWorkDoneCallbackInfo cb = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = [](WGPUQueueWorkDoneStatus, WGPUStringView, void *, void *) { g_clock.under_way.fetch_sub(1); };
    wgpuQueueOnSubmittedWorkDone(g_queue, cb);
    ++g_clock.shown, g_shown_pictures.fetch_add(1);
}

// The game shows a picture: all its moments, one after the other.
void tween_show(Job &shown) {
    TweenClock &c = g_clock;
    // (those before it that were never shown are drawn all the same: a later one may look at them)
    std::size_t at = c.kept.size();
    for (std::size_t i = 0; i < c.kept.size(); ++i)
        if (c.kept[i].ended && c.kept[i].frame_buffer == shown.frame_buffer) at = i;
    if (at == c.kept.size()) {
        while (!c.kept.empty() && c.kept.front().ended) tween_once(c.kept.front()), c.kept.pop_front();
        if (tween_options().forced) {
            execute(shown);
            ++g_clock.shown, g_shown_pictures.fetch_add(1);
            return;
        }
        at = 0;
    }
    TweenKept k;  // (nothing of it is kept: a film, or a picture shown before)
    const bool film = c.kept.empty() || !c.kept.front().ended || c.kept[at].frame_buffer != shown.frame_buffer;
    if (!film) {
        for (; at; --at) tween_once(c.kept.front()), c.kept.pop_front();
        k = std::move(c.kept.front());
        c.kept.pop_front();
    } else {
        k.whole = false;
    }
    ++c.pictures;
    const auto done = [&] {
        for (Job *j : k.jobs) tween_drop(j);
    };
    bool moves = false;
    for (const Job *j : k.jobs) moves = moves || j->move_count || !j->moves.empty();
    const int forced = tween_options().forced;
    GpuThread &th = *g_thread;
    if (forced) {
        const int n = k.whole && moves ? forced : 1;
        for (int i = 1; i <= n; ++i) tween_picture(k, shown, static_cast<float>(i) / static_cast<float>(n), i > 1);
        return done();
    }
    ps2::tween::Screen screen;
    {
        const std::lock_guard<std::mutex> hold(g_screen_mutex);
        screen = g_screen;
    }
    const double rate = tween_rate(), step = screen.follows ? static_cast<double>(screen.follows) : 1e9 / 60.0;
    const double now = static_cast<double>(tween_now()), started = static_cast<double>(shown.started);
    const double since = started - static_cast<double>(c.last_started);
    const int frames = c.last_started && since > 0 && since < 4.5 * step ? std::clamp(static_cast<int>(since / step + 0.5), 1, 4) : 1;
    c.last_started = shown.started;
    const double need = static_cast<double>(shown.arrived) - started + c.each + 5e5;
    if (rate <= 60 || !shown.started || need < 0 || need > 5 * step || th.settle.load()) {  // nobody keeps time, or a long stop
        tween_picture(k, shown, 1.0f, false);
        c.next = 0;
        return done();
    }
    // The lag: what all but the slowest two of the last 120 frames needed. More than the game waits for would hold it up.
    if (!c.frames++) c.lag = 0, std::fill(std::begin(c.needs), std::end(c.needs), 0.0);
    c.needs[c.need_at++ % 120] = need;
    double sorted[120];
    std::copy(std::begin(c.needs), std::end(c.needs), sorted);
    std::nth_element(sorted, sorted + 117, sorted + 120);
    const double aim = std::min(sorted[117], 1.6 * step);
    c.lag = aim > c.lag ? aim : std::max(aim, c.lag - 20e3);
    const double dur = frames * step;
    double from = started + c.lag;

    // Its moments: evenly spread where the rate is a multiple of the game's, else on the beat of the screen or of the limit.
    struct Moment { double due; float t; };
    Moment list[256];
    int n = 0;
    const int times = static_cast<int>(rate / 60.0 + 0.02);
    double refresh = screen.waits && screen.hz > 0 ? 1e9 / screen.hz : 0;
    const bool even = !refresh ? rate <= 1000 && std::fabs(rate / 60.0 - times) < 0.01 : std::fabs(screen.hz / 60.0 - std::round(screen.hz / 60.0)) < 0.02;
    const bool free = !refresh && rate > 1000;
    const bool only_one = !k.whole || !moves;
    if (even && !free) {
        int each = times;
        if (refresh) {  // (a picture stands for whole refreshes)
            const int there = static_cast<int>(std::round(screen.hz / 60.0));
            each = std::min(each, there);
            while (each > 1 && there % each) --each;
        }
        if (screen.follows && refresh) {  // the frames begin a sixteenth of a refresh after one: pictures go out in the middle
            const double first = refresh * 7 / 16;
            const int least = std::max(0, static_cast<int>(std::ceil((c.lag - first) / refresh)));
            if (least > c.steps_of_lag || c.lag < first + (c.steps_of_lag - 1) * refresh - 3e5) c.steps_of_lag = least;
            from = started + first + c.steps_of_lag * refresh;
        }
        const int all = std::min(each * frames, 256);
        for (; n < all; ++n) list[n] = {from + dur * n / all, static_cast<float>(n + 1) / static_cast<float>(all)};
    } else if (!free) {
        double beat = 1e9 / rate, base = 0;
        std::uint64_t seen = 0, period = 0;
        if (refresh) {
            if (screen.timing && screen.timing(seen, period) && period > 1000000) refresh = static_cast<double>(period), base = static_cast<double>(seen) + refresh * 0.5;
            beat = refresh * std::max(1.0, std::ceil(refresh > 0 ? 1e9 / rate / refresh - 0.02 : 1.0));
        }
        if (c.next <= from || c.next > from + 1.5 * beat) {
            c.next = base > 0 ? base + std::ceil((from - base) / refresh + 1e-6) * refresh : from + beat;
        } else if (base > 0) {  // drift between the two clocks
            const double off = (c.next - base) / refresh;
            c.next -= (off - std::round(off)) * refresh * 0.1;
        }
        for (; c.next <= from + dur && n < 256; c.next += beat) list[n++] = {c.next, static_cast<float>((c.next - from) / dur)};
        if (!n) list[n++] = {from + dur, 1.0f};
    }

    bool any = false;
    const auto show = [&](float t) {
        if (!only_one) tween_picture(k, shown, t, any);
        else if (any) tween_same(shown);
        else tween_picture(k, shown, 1.0f, false);
        any = true;
    };
    const auto room = [&](int most) {  // the card has not more than that to do
        wgpuDevicePoll(g_device, false, nullptr);
        return c.under_way.load() <= most;
    };
    if (free) {
        for (;;) {
            tween_wait(from);
            while (!room(1) && !th.settle.load() && static_cast<double>(tween_now()) < from + dur) std::this_thread::sleep_for(std::chrono::microseconds(100));
            const double here = static_cast<double>(tween_now());
            // (the last one is the game's own; it goes out before the next picture is due)
            const bool last = th.settle.load() || here + (only_one ? 1.5e6 : 2 * c.each) >= from + dur;
            show(last ? 1.0f : static_cast<float>(std::clamp((here - from) / dur, 0.02, 1.0)));
            if (last) break;
            if (only_one) tween_wait(here + 1e6);  // (a thousand a second of the same are enough)
        }
    } else {
        for (int i = 0; i < n; ++i) {
            const bool last = i + 1 == n;
            if (!last && static_cast<double>(tween_now()) > list[i + 1].due) continue;  // its time has passed
            tween_wait(list[i].due);
            if (th.settle.load()) {
                show(1.0f);
                break;
            }
            if (!(last && !any) && !room(refresh ? 2 : 1)) continue;  // the card has enough to do
            const double off = static_cast<double>(tween_now()) - list[i].due;
            c.worst = std::max(c.worst, off), c.late += off > 1e6;
            show(list[i].t);
        }
    }
    done();
    if (tween_options().log) {
        const std::uint64_t when = tween_now();
        if (!c.logged) c.logged = when;
        if (const double seconds = static_cast<double>(when - c.logged) / 1e9; seconds >= 1.0) {
            std::fprintf(stderr, "[tween] %.1f pictures a second of %.1f; each %.2f ms, lag %.1f ms, late %u, worst %.1f ms, the card has %d\n", c.shown / seconds, c.pictures / seconds, c.each / 1e6, c.lag / 1e6, c.late, c.worst / 1e6, c.under_way.load());
            c.shown = c.pictures = c.late = 0, c.worst = 0, c.logged = when;
        }
    }
}

// A job of FRAME RATE's, in order.
void tween_job(Job *job) {
    TweenClock &c = g_clock;
    if (job->present) {
        tween_show(*job);
        recycle(job);
        return;
    }
    if (c.kept.empty() || c.kept.back().ended) c.kept.push_back({job->picture, job->frame_buffer, job->whole});
    TweenKept &k = c.kept.back();
    k.frame_buffer = job->frame_buffer;
    k.whole = k.whole && job->whole;
    k.jobs.push_back(job);
    k.ended = job->ends;
    while (c.kept.size() > 3 && c.kept.front().ended) tween_once(c.kept.front()), c.kept.pop_front();  // (nobody shows them)
}
// Everything that is kept is done now: somebody is about to read the memory, or it goes on without.
void tween_settle() {
    TweenClock &c = g_clock;
    for (TweenKept &k : c.kept) tween_once(k);
    c.kept.clear();
    c.frames = 0, c.next = 0, c.last_started = 0;
}

void tween_drop(Job *job) {
    if (job->uses.fetch_sub(1) != 1) return;
    recycle(job);
}
