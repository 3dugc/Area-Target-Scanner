#include "Internal.h"
#include "OrbAccess.h"
#include <cstring>
#include <fstream>
#include <sqlite3.h>

namespace {
struct Database {
    sqlite3 *db = nullptr;
    ~Database() { if (db) sqlite3_close(db); }
    void open(const char *path) {
        Need(sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr) == SQLITE_OK,
             "database open");
        sqlite3_limit(db, SQLITE_LIMIT_LENGTH, 1024 * 1024);
        sqlite3_limit(db, SQLITE_LIMIT_SQL_LENGTH, 4096);
        Need(sqlite3_exec(db, "PRAGMA trusted_schema=OFF; PRAGMA query_only=ON; PRAGMA cache_size=-256; BEGIN",
                          nullptr, nullptr, nullptr) == SQLITE_OK, "read transaction");
        StatementSafety();
    }
    void StatementSafety() {
        sqlite3_set_authorizer(db, [](void*, int op, const char *name, const char*, const char*, const char *trigger) {
            if (trigger) return SQLITE_DENY;
            if (op == SQLITE_SELECT) return SQLITE_OK;
            if (op == SQLITE_READ && name &&
                (!strcmp(name, "keyframes") || !strcmp(name, "features") || !strcmp(name, "vocabulary")))
                return SQLITE_OK;
            return SQLITE_DENY;
        }, nullptr);
    }
};
struct Statement {
    sqlite3_stmt *s = nullptr;
    Statement(Database &db, const char *sql) {
        Need(sqlite3_prepare_v2(db.db, sql, -1, &s, nullptr) == SQLITE_OK, "statement");
    }
    ~Statement() { sqlite3_finalize(s); }
    bool next() {
        const auto code = sqlite3_step(s);
        Need(code == SQLITE_ROW || code == SQLITE_DONE, "read row");
        return code == SQLITE_ROW;
    }
    int index(int column) {
        int64_t value = sqlite3_column_int64(s, column);
        Need(sqlite3_column_type(s, column) == SQLITE_INTEGER && value >= 0 && value <= INT32_MAX, "index");
        return int(value);
    }
    float number(int column) {
        int type = sqlite3_column_type(s, column);
        float value = float(sqlite3_column_double(s, column));
        Need((type == SQLITE_INTEGER || type == SQLITE_FLOAT) && std::isfinite(value), "number");
        return value;
    }
    const uint8_t *blob(int column, int length) {
        Need(sqlite3_column_type(s, column) == SQLITE_BLOB && sqlite3_column_bytes(s, column) == length, "descriptor");
        const auto *p = static_cast<const uint8_t*>(sqlite3_column_blob(s, column));
        Need(p != nullptr, "empty blob");
        return p;
    }
};

// Read at most one keyframe of 2D points. XYZ and binary descriptors remain
// in a single immutable mapping, shared between retrieval and guided rescue.
int indexDatabase(ATV7Context& ctx, const char *path) {
    Database db;
    db.open(path);
    auto h = ctx.visual.get();
    const auto map = atx::mix::view(ctx.guided.get());
    Need(map.count > 0 && map.count <= 200000 && map.ids && map.desc && map.xyz, "ORB map");
    Statement words(db, "SELECT word_id, descriptor, idf_weight FROM vocabulary ORDER BY word_id LIMIT 4097");
    int last = -1, count = 0;
    while (words.next()) {
        const int id = words.index(0);
        Need(id > last && id < 65536 && ++count <= 4096, "vocabulary bounds");
        Need(vl_add_vocabulary_word(h, id, words.blob(1,32), 32, words.number(2)) == 1, "vocabulary");
        last = id;
    }
    Need(count > 0 && count * int64_t(map.count) <= 200000000, "vocabulary work limit");
    Statement frames(db, "SELECT id, pose FROM keyframes ORDER BY id LIMIT 1001");
    Statement rows(db, "SELECT keyframe_id,x,y,x3d,y3d,z3d,descriptor FROM features "
                       "ORDER BY keyframe_id,id LIMIT 200001");
    std::vector<float> xy;
    bool more = rows.next();
    int cursor = 0, views = 0;
    last = -1;
    while (frames.next()) {
        const int id = frames.index(0);
        Need(id > last && ++views <= 1000 && size_t(id) < ctx.corrections.size(), "keyframe ID");
        last = id;
        const auto *raw = frames.blob(1,128);
        float pose[16];
        for (int j=0; j<16; ++j) {
            double d;
            memcpy(&d, raw + j*8, 8);
            pose[j] = float(d);
        }
        Need(Rigid(pose), "keyframe pose");
        const int begin = cursor;
        xy.clear();
        while (more && rows.index(0) == id) {
            Need(cursor < map.count && cursor - begin < 2000 && map.ids[cursor] == id, "ORB view");
            Need(!memcmp(rows.blob(6,32), map.desc + 32*cursor, 32), "descriptor mismatch");
            for (int j=0; j<3; ++j)
                Need(map.xyz[3*cursor+j] == rows.number(3+j), "coordinate mismatch");
            xy.push_back(rows.number(1));
            xy.push_back(rows.number(2));
            ++cursor;
            more = rows.next();
        }
        if (cursor == begin)
            Need(vl_add_keyframe(h,id,pose,nullptr,0,nullptr,nullptr) == 1, "empty keyframe");
        else
            Need(vl_add_keyframe_view(h,id,pose,map.desc+32*begin,cursor-begin,
                                      map.xyz+3*begin,xy.data()) == 1, "keyframe");
    }
    Need(views > 0 && !more && cursor == map.count && vl_build_index(h) == 1, "index build");
    return cursor;
}
} // namespace

ATV7Context* atv7_create(const char *compiledModel) {
    try {
        static const bool installed = vl_install_orb_scratch() == 1;
        if (!installed || !compiledModel) return nullptr;
        std::unique_ptr<ATV7Context> ctx(new ATV7Context);
        ctx->model.reset(XFeatCoreMLCreate(compiledModel, 1));
        if (!ctx->model) return nullptr;
        return ctx.release();
    } catch (...) { return nullptr; }
}

void atv7_destroy(ATV7Context *ctx) { delete ctx; }

int atv7_load(ATV7Context *ctx, const char *database, const char *directory, const char *xfeatSHA) {
    if (!ctx || !database || !directory || !xfeatSHA || ctx->guided) return -1;
    try {
        const std::string root = std::string(directory) + "/";
        std::ifstream input(root + "corrections.bin", std::ios::binary | std::ios::ate);
        auto size = input.tellg();
        Need(size >= 76 && size <= 76 + 8192*120, "correction table length");
        std::vector<uint8_t> table(static_cast<size_t>(size));
        input.seekg(0);
        Need(bool(input.read(reinterpret_cast<char*>(table.data()), size)) &&
             atx::refinement::load(table.data(), table.size(), xfeatSHA, ctx->corrections),
             "correction table binding");
        ctx->guided.reset(go_create());
        ctx->visual.reset(vl_create());
        Need(ctx->guided && ctx->visual && vl_set_recovery_mode(ctx->visual.get(),0) == 1, "visual engine");
        Need(go_map(ctx->guided.get(), (root+"reference.orb").c_str()) > 0, "ORB mapping");
        int count = indexDatabase(*ctx, database);
        ctx->route = std::make_unique<atx::Route>(root+"xfeat.bin", true, true);
        return count;
    } catch (...) { return -1; }
}
