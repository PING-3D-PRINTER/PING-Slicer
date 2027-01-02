// PING 照片磚：兩圈洗料塔、加速度上限、螺旋抬升座標、絨毛只加外表面（規格 照片磚_核心規格.md §12 R12-13～R12-16）
#include <catch2/catch_all.hpp>

#include <cmath>
#include <fstream>
#include <regex>
#include <sstream>

#include <boost/filesystem.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/GCodeWriter.hpp"
#include "libslic3r/GCode/PingCycleTower.hpp"
#include "libslic3r/Feature/FuzzySkin/FuzzySkin.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"

using namespace Slic3r;

// ── R12-16：座標近 0 不得寫成科學記號 ─────────────────────────────────────────────────────────────
static std::string spiral_lift_at(double x, double y)
{
    GCodeWriter writer;
    FullPrintConfig full;
    full.gcode_flavor.value       = gcfKlipper;
    full.enable_arc_fitting.value = false;
    full.z_hop.values             = {0.4};
    full.travel_speed.value       = 250.;
    writer.apply_print_config(full);
    writer.set_extruders({0});
    writer.set_extruder(0);
    writer.set_is_first_layer(false);
    writer.travel_to_xyz(Vec3d(x, y, 5.05));
    writer.set_current_position_clear(true);
    return writer.eager_lift(LiftType::SpiralLift);
}

TEST_CASE("PingTwoLap: spiral lift never writes scientific notation", "[PingTwoLap]")
{
    // y=0：螺旋走到半圈時 sin 是 1e-16 級 ⇒ 修之前會寫成 `Y-2.9e-17`，Klipper 讀成 E-17＝擠出機倒退
    const std::regex sci("[0-9][eE][-+]?[0-9]");
    for (const Vec2d& p : { Vec2d(12.5, 0.), Vec2d(0., 0.), Vec2d(-7.3, 3.) }) {
        const std::string g = spiral_lift_at(p.x(), p.y());
        INFO(g);
        REQUIRE(g.find("G1 X") != std::string::npos);
        CHECK_FALSE(std::regex_search(g, sci));
    }
    // 一般座標維持原本 6 位有效數字的寫法（沒中這個錯的檔逐位不變）
    std::ostringstream last;
    last << "G1 X" << 12.3456789 << " Y" << -3.21 << " Z" << 5.45 << "\n";
    CHECK(spiral_lift_at(12.3456789, -3.21).find(last.str()) != std::string::npos);
}

// ── R12-14：塔底加速度上限 ───────────────────────────────────────────────────────────────────────
TEST_CASE("PingTwoLap: acceleration cap only lowers, and 0 means no cap", "[PingTwoLap]")
{
    GCodeWriter writer;
    FullPrintConfig full;
    full.gcode_flavor.value = gcfKlipper;
    full.machine_max_acceleration_extruding.values = {8000., 8000.};
    full.machine_max_acceleration_travel.values    = {8000., 8000.};
    full.machine_max_acceleration_x.values         = {8000., 8000.};
    full.machine_max_acceleration_y.values         = {8000., 8000.};
    writer.apply_print_config(full);
    writer.set_ping_acceleration_cap(5000);
    CHECK(writer.set_accel_and_jerk(8000, 0).find("ACCEL=5000") != std::string::npos);
    CHECK(writer.set_accel_and_jerk(500, 0).find("ACCEL=500") != std::string::npos);
    CHECK(writer.set_print_acceleration(8000).find("ACCEL=5000") != std::string::npos);
    writer.set_ping_acceleration_cap(0);
    CHECK(writer.set_accel_and_jerk(8000, 0).find("ACCEL=8000") != std::string::npos);
}

// ── R12-13：兩圈塔 ──────────────────────────────────────────────────────────────────────────────
static PingCycle::Tower make_tower(int colours, int upper_laps, int base_laps = 6, float nozzle = 0.4f)
{
    PingCycle::Settings st;
    st.enabled    = true;
    st.mode       = "dual";
    st.stages     = { { {1}, 1 }, { {0}, base_laps - 1 } };
    st.size_mm    = 35.f;
    st.upper_laps = upper_laps;
    const std::vector<std::string> ramp[] = { {}, {}, {"M6051 S1", "M6051 S0"}, {"M6051 S1", "M6051 S0.8", "M6051 S0"},
        {"M6051 S1", "M6051 S0.88", "M6051 S0.55", "M6051 S0"}, {"M6051 S1", "M6051 S0.9", "M6051 S0.7", "M6051 S0.4", "M6051 S0"} };
    std::map<int, std::string> palette;
    for (int i = 0; i < colours; ++i)
        palette[i] = ramp[colours][i];
    return PingCycle::Tower(st, palette, nozzle, Point(0, 0), 35.f, false);
}

TEST_CASE("PingTwoLap: when the tower switches to two laps", "[PingTwoLap]")
{
    for (int k : {2, 3, 4}) {
        const auto t = make_tower(k, 2);
        CHECK(t.two_laps_enabled());
        CHECK_FALSE(t.two_laps_at(0.25));
        CHECK_FALSE(t.two_laps_at(2.05));
        CHECK(t.two_laps_at(2.25));
    }
    CHECK_FALSE(make_tower(4, 0).two_laps_at(10.));        // 舊檔沒有這個鍵 ⇒ 照舊
    CHECK_FALSE(make_tower(5, 2).two_laps_at(10.));        // 5 色沒驗過權重 ⇒ 照舊圈數
    CHECK_FALSE(make_tower(4, 2, 6, 0.6f).two_laps_enabled());   // 同一份 3MF 改選 0.6／1.0 重切 ⇒ 照舊圈數
    CHECK_FALSE(make_tower(4, 2, 6, 1.0f).two_laps_enabled());
    // 塔速：5.06 以下跟外牆速度，以上只受 11 mm³/s 管
    auto         t    = make_tower(4, 2);
    const double mm3  = t.geometry_for(0.2f, false).mm3_per_mm;
    CHECK_THAT(t.two_lap_speed(120., mm3, 5.05), Catch::Matchers::WithinAbs(120., 1e-9));
    CHECK_THAT(t.two_lap_speed(120., mm3, 5.25), Catch::Matchers::WithinAbs(11. / mm3, 1e-9));
    CHECK(11. / mm3 > 150.);
    // 深色＝由淺到深的後半
    CHECK_FALSE(t.is_dark_tool(0));
    CHECK_FALSE(t.is_dark_tool(1));
    CHECK(t.is_dark_tool(2));
    CHECK(t.is_dark_tool(3));
    CHECK_FALSE(make_tower(3, 2).is_dark_tool(1));
}

static double distance_to_path(const Point& p, const Polyline& path)
{
    double best = std::numeric_limits<double>::max();
    for (const Line& l : path.lines())
        best = std::min(best, l.distance_to(p));
    return best;
}

// 每個顏色的路徑＝內圈一段接外圈一段；各段合起來剛好把兩圈各鋪滿一次
TEST_CASE("PingTwoLap: colours share two laps without gaps or overlaps", "[PingTwoLap]")
{
    auto t = make_tower(4, 2);
    const PingCycle::LayerGeometry& g = t.geometry_for(0.2f, false);
    REQUIRE(g.problem.empty());
    REQUIRE(g.loops.size() == 6);
    const double inner = g.loops[4].length(), outer = g.loops[5].length();
    for (const std::vector<unsigned int>& tools : { std::vector<unsigned int>{0}, {0, 3}, {3, 0, 1}, {0, 1, 2, 3} })
        for (int layer : {10, 11, 237}) {
            const auto visits = t.two_lap_visits(g, tools, layer);
            REQUIRE(visits.size() == tools.size());
            // 權重照規格 R12-13 寫死，不用產品自己的表當答案
            static const std::vector<double> spec[] = { {1.}, {.5, .5}, {.4, .35, .25}, {.35, .3, .2, .15} };
            const std::vector<double>& w = spec[tools.size() - 1];
            double total = 0., links = 0.;
            for (size_t i = 0; i < visits.size(); ++i) {
                CHECK(visits[i].tool == tools[i]);
                const size_t n = visits.size();
                const double want = w[i] * inner + w[(i + 1) % n] * outer;
                CHECK_THAT(unscale_(visits[i].path.length()), Catch::Matchers::WithinAbs(unscale_(want), 1.));    // 內圈接到外圈那一小段不到 1 mm
                total += visits[i].path.length();
                links += 1.;
                // 這一色的起點＝上一色內圈的終點：下一色起點離本色路徑不到 0.01 mm
                if (i + 1 < n)
                    CHECK(unscale_(distance_to_path(visits[i + 1].path.first_point(), visits[i].path)) < 0.01);
            }
            CHECK(unscale_(total - inner - outer) < 1. * links);
            CHECK(unscale_(total - inner - outer) > -0.1);
        }
    // 起點每層轉 0.381966 圈
    const Point a = t.two_lap_visits(g, {0, 3}, 20).front().path.first_point(), b = t.two_lap_visits(g, {0, 3}, 21).front().path.first_point();
    CHECK(unscale_((a - b).cast<double>().norm()) > 5.);
    auto along = [&](const Point& p) {                     // 這一點在內圈上走了幾分之幾圈
        double done = 0., best = std::numeric_limits<double>::max(), at = 0.;
        for (const Line& l : g.loops[4].lines()) {
            if (l.distance_to(p) < best) { best = l.distance_to(p); at = done + (p - l.a).cast<double>().norm(); }
            done += l.length();
        }
        return at / done;
    };
    double turn = along(b) - along(a);
    turn -= std::floor(turn);
    CHECK_THAT(std::min(std::abs(turn - 0.381966), std::abs(turn - (1. - 0.381966))), Catch::Matchers::WithinAbs(0., 0.01));
    CHECK(t.two_lap_visits(g, {0, 1, 2, 3, 4}, 20).empty());
}

// ── R12-15：絨毛只加外表面 ───────────────────────────────────────────────────────────────────────
TEST_CASE("PingTwoLap: fuzzy skin stays off the walls between two colours", "[PingTwoLap]")
{
    // 一塊 20×15 的磚左右兩色各一半，交界在 x=10。看左邊那個零件的外牆（中心線離輪廓 0.2 mm）
    auto rect = [](double x0, double y0, double x1, double y1) {
        return ExPolygon(Polygon::new_scale({ Vec2d(x0, y0), Vec2d(x1, y0), Vec2d(x1, y1), Vec2d(x0, y1) }));
    };
    const ExPolygons whole { rect(0., 0., 20., 15.) };
    const ExPolygons left { rect(0., 0., 10., 15.) };
    const coord_t    width = scaled<coord_t>(0.4);
    const Polygon    wall  = rect(0.2, 0.2, 9.8, 14.8).contour;

    SurfaceCollection slices;
    LayerRegionPtrs   regions;
    FullPrintConfig   full;
    ExtrusionEntityCollection loops, gaps;
    SurfaceCollection fills;
    ExPolygons        no_overlap;
    PerimeterGenerator g(&slices, &regions, 0.2, 5.05, Flow(0.4f, 0.2f, 0.4f), &full, &full, &full, false, &loops, &gaps, &fills, &no_overlap);
    g.layer_id = 20;
    FuzzySkinConfig cfg { FuzzySkinType::External, scaled<coord_t>(0.3), scaled<coord_t>(0.8), false, NoiseType::Classic, 1., 4, 0.5, FuzzySkinMode::Displacement };

    for (int round = 0; round < 20; ++round) {
        g.ping_fuzzy_surface = nullptr;                    // 舊行為：整圈都抖，交界也抖
        g.regions_by_fuzzify = { { cfg, {} } };
        const Polygon old = Feature::FuzzySkin::apply_fuzzy_skin(wall, g, 0, true);
        g.ping_fuzzy_surface = &whole;
        g.regions_by_fuzzify = { { cfg, Feature::FuzzySkin::surface_band(left, whole, width) } };
        const Polygon now = Feature::FuzzySkin::apply_fuzzy_skin(wall, g, 0, true);

        auto interface_wobble = [](const Polygon& p) {     // 交界那條牆（y 1～14）偏離 x=9.8 多少
            double worst = 0.;
            for (const Point& q : p.points)
                if (unscale_(q.x()) > 9. && unscale_(q.y()) > 1. && unscale_(q.y()) < 14.)
                    worst = std::max(worst, std::abs(unscale_(q.x()) - 9.8));
            return worst;
        };
        CHECK(interface_wobble(old) > 0.01);
        CHECK(interface_wobble(now) < 1e-4);
        for (const Point& corner : wall.points)            // 四個角留在原位
            CHECK(std::find(now.points.begin(), now.points.end(), corner) != now.points.end());
        // 正面、背面、左側面還是抖的
        int front = 0, back = 0, side = 0;
        for (const Point& q : now.points) {
            const double x = unscale_(q.x()), y = unscale_(q.y());
            if (x > 0.6 && x < 9.4) (y < 2. ? front : back) += 1;
            if (y > 0.6 && y < 14.4 && x < 2.) ++side;
        }
        CHECK(front >= 7);
        CHECK(back >= 7);
        CHECK(side >= 12);
        CHECK(now.is_valid());
        CHECK(now.area() > 0.95 * wall.area());            // 沒有缺角、沒有走回頭
        CHECK(now.area() < 1.05 * wall.area());
        // 交界牆的起訖剛好是兩個角，中間沒有多出來的折點
        int on_interface = 0;
        for (const Point& q : now.points)
            if (std::abs(unscale_(q.x()) - 9.8) < 1e-4) ++on_interface;
        CHECK(on_interface <= 4);                          // 兩個角＋最多兩個切帶子留下的共線點
    }

    // 窄色塊（1 mm 寬，正面只有 0.6 mm 可走）：不得走回頭、四角仍在
    const Polygon narrow = rect(5.2, 0.2, 5.8, 14.8).contour;
    for (int round = 0; round < 50; ++round) {
        g.ping_fuzzy_surface = &whole;
        g.regions_by_fuzzify = { { cfg, Feature::FuzzySkin::surface_band({ rect(5., 0., 6., 15.) }, whole, width) } };
        const Polygon now = Feature::FuzzySkin::apply_fuzzy_skin(narrow, g, 0, true);
        for (const Point& corner : narrow.points)
            CHECK(std::find(now.points.begin(), now.points.end(), corner) != now.points.end());
        CHECK(now.length() < narrow.length() + scale_(1.5));
    }
}

// ── R12-13：磚不在盤中央時，塔每一層都要在同一個地方 ───────────────────────────────────────────────
// T136 以前進塔沿用上一層最後那顆物件的原點 ⇒ 第 2 層起整座塔平移一個磚的偏移量（這裡是 30 mm），跟塔底錯開。
TEST_CASE("PingTwoLap: the tower stays put when the tile is off centre", "[PingTwoLap]")
{
    const int upper = GENERATE(0, 2);                      // 舊塔、兩圈塔都要對
    Model        model;
    ModelObject* obj = model.add_object();
    obj->name = "tile";
    const char* names[] = { "零件色1 #FFFFFF S1", "零件色2 #202221 S0" };
    for (int i = 0; i < 2; ++i) {
        TriangleMesh half = make_cube(10., 15., 6.);
        half.translate(Vec3f(float(10 * i), 0.f, 0.f));
        ModelVolume* v = obj->add_volume(std::move(half));
        v->name = names[i];
        v->config.set_key_value("extruder", new ConfigOptionInt(i + 1));
    }
    obj->add_instance()->set_offset(Vec3d(30., 0., 0.));
    obj->ensure_on_bed();
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_filaments(2);                           // 每個線材欄位都補成兩份
    for (const std::string& key : config.keys())           // 預設值裡的多值列舉沒帶對照表，匯出設定區時會當掉（從設定檔載入的會帶）
        if (auto* opt = config.option(key); opt->type() == coEnums)
            static_cast<ConfigOptionEnumsGeneric*>(opt)->keys_map = print_config_def.get(key)->enum_keys_map;
    config.set_deserialize_strict({ { "filament_map", "1,1" }, { "printable_area", "-150x-150,150x-150,150x150,-150x150" }, { "nozzle_diameter", "0.4" }, { "layer_height", "0.2" },
        { "initial_layer_print_height", "0.25" }, { "filament_diameter", "1.75,1.75" }, { "filament_colour", "#FFFFFF;#202221" }, { "single_extruder_multi_material", "1" }, { "flush_volumes_matrix", "0,100,100,0" },
        { "enable_prime_tower", "0" }, { "skirt_loops", "0" }, { "ping_pt_cycle", "1" }, { "ping_pt_cycle_mode", "dual" },
        { "ping_pt_cycle_laps", "E1:1,E0:5" }, { "ping_pt_cycle_size", "35" } });
    config.set_key_value("ping_pt_cycle_upper_laps", new ConfigOptionInt(upper));
    Print print;
    print.apply(model, config);
    print.set_status_silent();
    print.process();
    // 匯出要給有資料夾的路徑（Test::gcode() 給的是相對檔名，匯出時會去建空字串的資料夾）
    const boost::filesystem::path file = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("ping_two_lap_%%%%%%%%.gcode");
    GCodeProcessorResult result;
    print.export_gcode(file.string(), &result, nullptr);
    std::string gcode;
    {
        std::ifstream f(file.string(), std::ios::binary);
        gcode.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    boost::filesystem::remove(file);

    // 逐層收塔的擠出範圍
    std::istringstream in(gcode);
    std::string line;
    const std::regex axis("([XYE])(-?[0-9.]+)");
    double x = 0., y = 0.;
    bool   tower = false;
    std::vector<BoundingBoxf> layers;
    while (std::getline(in, line)) {
        if (line.find("PING photo-tile cycle tower begin") != std::string::npos) { layers.emplace_back(); tower = true; }
        else if (line.find("cycle tower visit begin") != std::string::npos) tower = true;
        else if (line.find("cycle tower end") != std::string::npos || line.find("cycle tower visit end") != std::string::npos) tower = false;
        if (line.compare(0, 3, "G1 ") != 0) continue;
        double nx = x, ny = y, e = 0.;
        const std::string cmd = line.substr(0, line.find(';'));
        for (std::sregex_iterator it(cmd.begin(), cmd.end(), axis), last; it != last; ++it)
            ((*it)[1] == "X" ? nx : (*it)[1] == "Y" ? ny : e) = std::stod((*it)[2]);
        if (tower && e > 0. && (nx != x || ny != y)) { layers.back().merge(Vec2d(x, y)); layers.back().merge(Vec2d(nx, ny)); }
        x = nx; y = ny;
    }
    REQUIRE(layers.size() > 20);
    for (const BoundingBoxf& b : layers) {
        REQUIRE(b.defined);
        CHECK((b.center() - layers.front().center()).norm() < 0.5);
    }
}
