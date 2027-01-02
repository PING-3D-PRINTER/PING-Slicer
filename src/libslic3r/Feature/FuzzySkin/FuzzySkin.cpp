#include <random>

#include "libslic3r/Algorithm/LineSplit.hpp"
#include "libslic3r/Arachne/utils/ExtrusionJunction.hpp"
#include "libslic3r/Arachne/utils/ExtrusionLine.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/PerimeterGenerator.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"

#include "FuzzySkin.hpp"

#include "libnoise/noise.h"

// #define DEBUG_FUZZY

using namespace Slic3r;

namespace Slic3r::Feature::FuzzySkin {

// Produces a random value between 0 and 1. Thread-safe.
static double random_value() {
    thread_local std::random_device rd;
    // Hash thread ID for random number seed if no hardware rng seed is available
    thread_local std::mt19937 gen(rd.entropy() > 0 ? rd() : std::hash<std::thread::id>()(std::this_thread::get_id()));
    thread_local std::uniform_real_distribution<double> dist(0.0, 1.0);
    return dist(gen);
}

class UniformNoise: public noise::module::Module {
    public:
        UniformNoise(): Module (GetSourceModuleCount ()) {};

        virtual int GetSourceModuleCount() const { return 0; }
        virtual double GetValue(double x, double y, double z) const { return random_value() * 2 - 1; }
};

static std::unique_ptr<noise::module::Module> get_noise_module(const FuzzySkinConfig& cfg) {
    if (cfg.noise_type == NoiseType::Perlin) {
        auto perlin_noise = noise::module::Perlin();
        perlin_noise.SetFrequency(1 / cfg.noise_scale);
        perlin_noise.SetOctaveCount(cfg.noise_octaves);
        perlin_noise.SetPersistence(cfg.noise_persistence);
        return std::make_unique<noise::module::Perlin>(perlin_noise);
    } else if (cfg.noise_type == NoiseType::Billow) {
        auto billow_noise = noise::module::Billow();
        billow_noise.SetFrequency(1 / cfg.noise_scale);
        billow_noise.SetOctaveCount(cfg.noise_octaves);
        billow_noise.SetPersistence(cfg.noise_persistence);
        return std::make_unique<noise::module::Billow>(billow_noise);
    } else if (cfg.noise_type == NoiseType::RidgedMulti) {
        auto ridged_multi_noise = noise::module::RidgedMulti();
        ridged_multi_noise.SetFrequency(1 / cfg.noise_scale);
        ridged_multi_noise.SetOctaveCount(cfg.noise_octaves);
        return std::make_unique<noise::module::RidgedMulti>(ridged_multi_noise);
    } else if (cfg.noise_type == NoiseType::Voronoi) {
        auto voronoi_noise = noise::module::Voronoi();
        voronoi_noise.SetFrequency(1 / cfg.noise_scale);
        voronoi_noise.SetDisplacement(1.0);
        return std::make_unique<noise::module::Voronoi>(voronoi_noise);
    } else {
        return std::make_unique<UniformNoise>();
    }
}

// Thanks Cura developers for this function.
void fuzzy_polyline(Points& poly, bool closed, coordf_t slice_z, const FuzzySkinConfig& cfg)
{
    std::unique_ptr<noise::module::Module> noise = get_noise_module(cfg);

    const double min_dist_between_points = cfg.point_distance * 3. / 4.; // hardcoded: the point distance may vary between 3/4 and 5/4 the supplied value
    const double range_random_point_dist = cfg.point_distance / 2.;
    double dist_left_over = random_value() * (min_dist_between_points / 2.); // the distance to be traversed on the line before making the first new point
    Point* p0 = &poly.back();
    Points out;
    out.reserve(poly.size());
    for (Point &p1 : poly)
    {
        if (!closed) {
            // Skip the first point for open path
            closed = true;
            p0 = &p1;
            continue;
        }
        // 'a' is the (next) new point between p0 and p1
        Vec2d  p0p1      = (p1 - *p0).cast<double>();
        double p0p1_size = p0p1.norm();
        double p0pa_dist = dist_left_over;
        for (; p0pa_dist < p0p1_size;
            p0pa_dist += min_dist_between_points + random_value() * range_random_point_dist)
        {
            Point pa = *p0 + (p0p1 * (p0pa_dist / p0p1_size)).cast<coord_t>();
            double r = noise->GetValue(unscale_(pa.x()), unscale_(pa.y()), slice_z) * cfg.thickness;
            out.emplace_back(pa + (perp(p0p1).cast<double>().normalized() * r).cast<coord_t>());
        }
        dist_left_over = p0pa_dist - p0p1_size;
        p0 = &p1;
    }
    while (out.size() < 3) {
        size_t point_idx = poly.size() - 2;
        out.emplace_back(poly[point_idx]);
        if (point_idx == 0)
            break;
        -- point_idx;
    }
    if (out.size() >= 3)
        poly = std::move(out);
}

// Thanks Cura developers for this function.
void fuzzy_extrusion_line(Arachne::ExtrusionJunctions& ext_lines, coordf_t slice_z, const FuzzySkinConfig& cfg, bool closed)
{
    std::unique_ptr<noise::module::Module> noise = get_noise_module(cfg);

    const double min_dist_between_points = cfg.point_distance * 3. / 4.; // hardcoded: the point distance may vary between 3/4 and 5/4 the supplied value
    const double range_random_point_dist = cfg.point_distance / 2.;
    const double min_extrusion_width = 0.01; // workaround for many print options. Need overwrite formula with the layer height parameter. The width must more than >>> layer_height * (1 - 0.25 * PI) * 1.05 <<< (last num is the coeff of overlay error case)
    double dist_left_over = random_value() * (min_dist_between_points / 2.); // the distance to be traversed on the line before making the first new point

    auto* p0 = &ext_lines.front();
    Arachne::ExtrusionJunctions out;
    out.reserve(ext_lines.size());
    for (auto& p1 : ext_lines) {
        // Orca: only skip the first point for closed path, open path should not skip any point
        if (closed) {
            if (p0->p == p1.p) { // Connect endpoints.
                out.emplace_back(p1.p, p1.w, p1.perimeter_index);
                continue;
            }
        }

        // 'a' is the (next) new point between p0 and p1
        Vec2d  p0p1 = (p1.p - p0->p).cast<double>();
        double p0p1_size = p0p1.norm();
        double p0pa_dist = dist_left_over;
        for (; p0pa_dist < p0p1_size; p0pa_dist += min_dist_between_points + random_value() * range_random_point_dist) {
            Point pa = p0->p + (p0p1 * (p0pa_dist / p0p1_size)).cast<coord_t>();
            double r = noise->GetValue(unscale_(pa.x()), unscale_(pa.y()), slice_z) * cfg.thickness;
            switch (cfg.mode) { //the curly code for testing
                case FuzzySkinMode::Displacement :
                    out.emplace_back(pa + (perp(p0p1).cast<double>().normalized() * r).cast<coord_t>(), p1.w, p1.perimeter_index);
                    break;
                case FuzzySkinMode::Extrusion :
                    out.emplace_back(pa, std::max(p1.w + r + min_extrusion_width,  min_extrusion_width), p1.perimeter_index); 
                    break;
                case FuzzySkinMode::Combined :
                    double rad = std::max(p1.w + r + min_extrusion_width,  min_extrusion_width);
                    out.emplace_back(pa + (perp(p0p1).cast<double>().normalized() * ((rad  - p1.w) / 2)).cast<coord_t>(), rad, p1.perimeter_index); //0.05 - minimum width of extruded line
                    break;
            }
        }
        dist_left_over = p0pa_dist - p0p1_size;
        p0 = &p1;
    }

    while (out.size() < 3) {
        size_t point_idx = ext_lines.size() - 2;
        out.emplace_back(ext_lines[point_idx].p, ext_lines[point_idx].w, ext_lines[point_idx].perimeter_index);
        if (point_idx == 0)
            break;
        --point_idx;
    }

    if (ext_lines.back().p == ext_lines.front().p) { // Connect endpoints.
        out.front().p = out.back().p;
        out.front().w = out.back().w;
    }

    if (out.size() >= 3)
        ext_lines = std::move(out);
}

// ── PING 照片磚：絨毛只加在物件外表面（規格 §12 R12-15，Eric 2027-01-02）────────────────────────────────
// 每個顏色是獨立零件，兩色交界的牆對零件來說也是外牆 ⇒ 原本連交界都抖，邊緣就毛。
// 做法：拿整層合起來的輪廓做一條窄帶，只有落在帶子裡的外牆段才抖；段的兩端與尖角留在原位，交界才會準。
static const coord_t kSurfaceTol   = scaled<coord_t>(0.03);   // 外牆中心線離輪廓半條線寬，再放這麼多容許切片誤差
static const double  kCornerMargin = scaled<double>(0.1);     // 離段的兩端這麼近就不放抖動點

ExPolygons surface_band(const ExPolygons& region, const ExPolygons& surface, coord_t ext_perimeter_width)
{
    return diff_ex(region, offset_ex(surface, -float(ext_perimeter_width / 2 + kSurfaceTol)));
}

// 交界牆剛離開角落時有一小截（約 kSurfaceTol）還在帶子裡，不能算表面。判準＝被帶子切出來的、而且很短。
static Algorithm::SplittedLine split_by_surface(Algorithm::SplittedLine line)
{
    for (size_t i = 0; i + 1 < line.size(); ++i)
        if (line[i].clipped && (!line[i].is_src() || !line[i + 1].is_src()) &&
            (line[i + 1].p - line[i].p).cast<double>().norm() < 4. * double(kSurfaceTol))
            line[i].clipped = false;
    return line;
}

// 走一遍：每個原始點都留在原位；表面段（在尖角處分開）交給 fuzz(頭, 尾) 產生中間點
template<class Keep, class Fuzz>
static void walk_surface_runs(const Algorithm::SplittedLine& line, Keep&& keep, Fuzz&& fuzz)
{
    auto is_corner = [&line](size_t i) {
        const Vec2d a = (line[i].p - line[i - 1].p).cast<double>(), b = (line[i + 1].p - line[i].p).cast<double>();
        return a.dot(b) < 0.87 * a.norm() * b.norm();   // 轉超過 30 度
    };
    for (size_t i = 0; i < line.size();) {
        keep(line[i]);
        if (!line[i].clipped || i + 1 >= line.size()) {
            ++i;
            continue;
        }
        size_t e = i + 1;
        while (e + 1 < line.size() && line[e].clipped && !is_corner(e))
            ++e;
        fuzz(i, e);
        i = e;
    }
}

static Polygon fuzzy_surface_only(const Polygon& polygon, const ExPolygons& band, coordf_t slice_z, const FuzzySkinConfig& cfg)
{
    Algorithm::SplittedLine line = Algorithm::split_line(polygon, band, true);
    if (line.empty())
        return polygon;                                   // 整圈都不在表面
    line.emplace_back(line.front().p, false, line.front().src_idx);   // split_line 對閉合圈不含收尾點，補回來才看得到最後一條邊
    line = split_by_surface(std::move(line));

    const std::unique_ptr<noise::module::Module> noise = get_noise_module(cfg);
    const double step_min = cfg.point_distance * 3. / 4., step_rand = cfg.point_distance / 2.;   // 同 fuzzy_polyline()
    Polygon out;
    walk_surface_runs(line, [&out](const Algorithm::SplitLineJunction& j) { out.points.push_back(j.p); },
        [&](size_t first, size_t last) {
            double total = 0.;
            for (size_t i = first; i < last; ++i)
                total += (line[i + 1].p - line[i].p).cast<double>().norm();
            double at = kCornerMargin + random_value() * (step_min / 2.), done = 0.;   // at＝從段頭量起的距離
            for (size_t i = first; i < last; ++i) {
                const Vec2d  v   = (line[i + 1].p - line[i].p).cast<double>();
                const double len = v.norm();
                for (; at < done + len && at < total - kCornerMargin; at += step_min + random_value() * step_rand) {
                    const Point  pa = line[i].p + (v * ((at - done) / len)).cast<coord_t>();
                    const double r  = noise->GetValue(unscale_(pa.x()), unscale_(pa.y()), slice_z) * cfg.thickness;
                    out.points.push_back(pa + (perp(v).normalized() * r).cast<coord_t>());
                }
                if (i + 1 < last)
                    out.points.push_back(line[i + 1].p);   // 段裡面的原始點（不是尖角）也留著，曲面才不會走樣
                done += len;
            }
        });
    if (out.points.size() > 1 && out.points.front() == out.points.back())
        out.points.pop_back();
    return out;
}

static void fuzzy_surface_only(Arachne::ExtrusionLine& extrusion, const ExPolygons& band, coordf_t slice_z, const FuzzySkinConfig& cfg)
{
    Algorithm::SplittedLine line = Algorithm::split_line(extrusion, band, false);
    if (line.empty())
        return;
    line = split_by_surface(std::move(line));
    const Arachne::ExtrusionJunctions src = extrusion.junctions;
    auto to_junction = [&src](const Algorithm::SplitLineJunction& j) {
        Arachne::ExtrusionJunction res = src[j.get_src_index()];
        res.p = j.p;
        return res;
    };
    Arachne::ExtrusionJunctions out;
    walk_surface_runs(line, [&](const Algorithm::SplitLineJunction& j) { out.push_back(to_junction(j)); },
        [&](size_t first, size_t last) {
            Arachne::ExtrusionJunctions run;
            for (size_t i = first; i <= last; ++i)
                run.push_back(to_junction(line[i]));
            Points fixed;
            for (const auto& j : run)
                fixed.push_back(j.p);
            fuzzy_extrusion_line(run, slice_z, cfg, false);
            // 段太短時 fuzzy_extrusion_line 會拿原來的點湊滿三個；段頭段尾已經由 keep 放了，再放一次路徑會走回頭
            const size_t before = out.size();
            for (const auto& j : run)
                if (std::find(fixed.begin(), fixed.end(), j.p) == fixed.end())
                    out.push_back(j);
            if (out.size() == before)                     // 段太短、一個絨毛點都放不下：中間的原始點照留，曲面才不會被拉直
                for (size_t i = first + 1; i < last; ++i)
                    out.push_back(to_junction(line[i]));
        });
    extrusion.junctions = std::move(out);
}

void group_region_by_fuzzify(PerimeterGenerator& g)
{
    g.regions_by_fuzzify.clear();
    g.has_fuzzy_skin = false;
    g.has_fuzzy_hole = false;

    std::unordered_map<FuzzySkinConfig, SurfacesPtr> regions;
    for (auto region : *g.compatible_regions) {
        const auto&           region_config = region->region().config();
        const FuzzySkinConfig cfg{region_config.fuzzy_skin,
                                  scaled<coord_t>(region_config.fuzzy_skin_thickness.value),
                                  scaled<coord_t>(region_config.fuzzy_skin_point_distance.value),
                                  region_config.fuzzy_skin_first_layer,
                                  region_config.fuzzy_skin_noise_type,
                                  region_config.fuzzy_skin_scale,
                                  region_config.fuzzy_skin_octaves,
                                  region_config.fuzzy_skin_persistence,
                                  region_config.fuzzy_skin_mode};
        auto&                 surfaces = regions[cfg];
        for (const auto& surface : region->slices.surfaces) {
            surfaces.push_back(&surface);
        }

        if (cfg.type != FuzzySkinType::None) {
            g.has_fuzzy_skin = true;
            if (cfg.type != FuzzySkinType::External) {
                g.has_fuzzy_hole = true;
            }
        }
    }

    const bool surface_only = g.ping_fuzzy_surface != nullptr && g.has_fuzzy_skin;
    if (regions.size() == 1 && !surface_only) { // optimization
        g.regions_by_fuzzify[regions.begin()->first] = {};
        return;
    }

    for (auto& it : regions) {
        g.regions_by_fuzzify[it.first] = offset_ex(it.second, ClipperSafetyOffset);
    }

    if (surface_only)   // PING 照片磚：見上面 fuzzy_surface_only() 的說明
        for (auto& it : g.regions_by_fuzzify)
            it.second = surface_band(it.second, *g.ping_fuzzy_surface, g.ext_perimeter_flow.scaled_width());
}

bool should_fuzzify(const FuzzySkinConfig& config, const int layer_id, const size_t loop_idx, const bool is_contour)
{
    const auto fuzziy_type = config.type;

    if (fuzziy_type == FuzzySkinType::None|| fuzziy_type == FuzzySkinType::Disabled_fuzzy) {
        return false;
    }
    if (!config.fuzzy_first_layer && layer_id <= 0) {
        // Do not fuzzy first layer unless told to
        return false;
    }

    const bool fuzzify_contours = loop_idx == 0 || fuzziy_type == FuzzySkinType::AllWalls;
    const bool fuzzify_holes    = fuzzify_contours && (fuzziy_type == FuzzySkinType::All || fuzziy_type == FuzzySkinType::AllWalls);

    return is_contour ? fuzzify_contours : fuzzify_holes;
}

Polygon apply_fuzzy_skin(const Polygon& polygon, const PerimeterGenerator& perimeter_generator, const size_t loop_idx, const bool is_contour)
{
    Polygon fuzzified;

    const auto  slice_z = perimeter_generator.slice_z;
    const auto& regions = perimeter_generator.regions_by_fuzzify;
    if (perimeter_generator.ping_fuzzy_surface != nullptr) {
        fuzzified = polygon;
        for (const auto& region : regions)
            if (should_fuzzify(region.first, perimeter_generator.layer_id, loop_idx, is_contour))
                fuzzified = fuzzy_surface_only(fuzzified, region.second, slice_z, region.first);
        return fuzzified;
    }
    if (regions.size() == 1) { // optimization
        const auto& config  = regions.begin()->first;
        const bool  fuzzify = should_fuzzify(config, perimeter_generator.layer_id, loop_idx, is_contour);
        if (!fuzzify) {
            return polygon;
        }

        fuzzified = polygon;
        fuzzy_polyline(fuzzified.points, true, slice_z, config);
        return fuzzified;
    }

    // Find all affective regions
    std::vector<std::pair<const FuzzySkinConfig&, const ExPolygons&>> fuzzified_regions;
    fuzzified_regions.reserve(regions.size());
    for (const auto& region : regions) {
        if (should_fuzzify(region.first, perimeter_generator.layer_id, loop_idx, is_contour)) {
            fuzzified_regions.emplace_back(region.first, region.second);
        }
    }
    if (fuzzified_regions.empty()) {
        return polygon;
    }

#ifdef DEBUG_FUZZY
    {
        int i = 0;
        for (const auto& r : fuzzified_regions) {
            BoundingBox bbox = get_extents(perimeter_generator.slices->surfaces);
            bbox.offset(scale_(1.));
            ::Slic3r::SVG svg(debug_out_path("fuzzy_traverse_loops_%d_%d_%d_region_%d.svg", perimeter_generator.layer_id,
                                             is_contour ? 0 : 1, loop_idx, i)
                                  .c_str(),
                              bbox);
            svg.draw_outline(perimeter_generator.slices->surfaces);
            svg.draw_outline(polygon, "green");
            svg.draw(r.second, "red", 0.5);
            svg.draw_outline(r.second, "red");
            svg.Close();
            i++;
        }
    }
#endif

    // Split the loops into lines with different config, and fuzzy them separately
    fuzzified = polygon;
    for (const auto& r : fuzzified_regions) {
        const auto splitted = Algorithm::split_line(fuzzified, r.second, true);
        if (splitted.empty()) {
            // No intersection, skip
            continue;
        }

        // Fuzzy splitted polygon
        if (std::all_of(splitted.begin(), splitted.end(), [](const Algorithm::SplitLineJunction& j) { return j.clipped; })) {
            // The entire polygon is fuzzified
            fuzzy_polyline(fuzzified.points, true, slice_z, r.first);
        } else {
            Points segment;
            segment.reserve(splitted.size());
            fuzzified.points.clear();

            const auto fuzzy_current_segment = [&segment, &fuzzified, &r, slice_z]() {
                // Orca: non fuzzy points to isolate fuzzy region
                const auto front = segment.front();
                const auto back  = segment.back();
 
                fuzzy_polyline(segment, false, slice_z, r.first);
                //Orca: only add non fuzzy point if it's not in the polygon closing point.
                if (!fuzzified.points.empty()
                    && fuzzified.points.back() != front) {
                    fuzzified.points.push_back(front);
                }
                fuzzified.points.insert(fuzzified.points.end(), segment.begin(), segment.end());
                //Orca: only add non fuzzy point if it's not in the polygon closing point.
                if (!fuzzified.points.empty() && fuzzified.points.back() != front) {
                    fuzzified.points.push_back(back);
                }
                segment.clear();
            };

            for (const auto& p : splitted) {
                if (p.clipped) {
                    segment.push_back(p.p);
                } else {
                    if (segment.empty()) {
                        fuzzified.points.push_back(p.p);
                    } else {
                        segment.push_back(p.p);
                        fuzzy_current_segment();
                    }
                }
            }
            if (!segment.empty()) {
                // Close the loop
                segment.push_back(splitted.front().p);
                fuzzy_current_segment();
            }
        }
    }
 
    // Orca: ensure the loop is closed after fuzzification 
    if (!fuzzified.points.empty() && fuzzified.points.front() != fuzzified.points.back()) {
        fuzzified.points.back() = fuzzified.points.front();
    }
 
    return fuzzified;
}

void apply_fuzzy_skin(Arachne::ExtrusionLine* extrusion, const PerimeterGenerator& perimeter_generator, const bool is_contour)
{
    const auto  slice_z = perimeter_generator.slice_z;
    const auto& regions = perimeter_generator.regions_by_fuzzify;
    if (perimeter_generator.ping_fuzzy_surface != nullptr) {
        for (const auto& region : regions)
            if (should_fuzzify(region.first, perimeter_generator.layer_id, extrusion->inset_idx, is_contour))
                fuzzy_surface_only(*extrusion, region.second, slice_z, region.first);
        return;
    }
    if (regions.size() == 1) { // optimization
        const auto& config  = regions.begin()->first;
        const bool  fuzzify = should_fuzzify(config, perimeter_generator.layer_id, extrusion->inset_idx, is_contour);
        if (fuzzify)
            fuzzy_extrusion_line(extrusion->junctions, slice_z, config);
    } else {
        // Find all affective regions
        std::vector<std::pair<const FuzzySkinConfig&, const ExPolygons&>> fuzzified_regions;
        fuzzified_regions.reserve(regions.size());
        for (const auto& region : regions) {
            if (should_fuzzify(region.first, perimeter_generator.layer_id, extrusion->inset_idx, is_contour)) {
                fuzzified_regions.emplace_back(region.first, region.second);
            }
        }
        if (!fuzzified_regions.empty()) {
 
#ifdef DEBUG_FUZZY
            {
                int i = 0;
                for (const auto& r : fuzzified_regions) {
                    BoundingBox bbox = get_extents(perimeter_generator.slices->surfaces);
                    bbox.offset(scale_(1.));
                    ::Slic3r::SVG svg(debug_out_path("fuzzy_traverse_loops_%d_%d_%d_region_%d.svg", perimeter_generator.layer_id,
                                                     is_contour ? 0 : 1, extrusion->inset_idx, i)
                                          .c_str(),
                                      bbox);

                    // Convert extrusion line to polygon for visualization
                    Polygon extrusion_polygon;
                    extrusion_polygon.points.reserve(extrusion->junctions.size());
                    for (const auto& junction : extrusion->junctions) {
                        extrusion_polygon.points.push_back(junction.p);
                    }

                    svg.draw_outline(perimeter_generator.slices->surfaces);
                    svg.draw_outline(extrusion_polygon, "green");
                    svg.draw(r.second, "red", 0.5);
                    svg.draw_outline(r.second, "red");
                    svg.Close();
                    i++;
                }
            }
#endif

            // Split the loops into lines with different config, and fuzzy them separately
            for (const auto& r : fuzzified_regions) {
                const auto splitted = Algorithm::split_line(*extrusion, r.second, false);
                if (splitted.empty()) {
                    // No intersection, skip
                    continue;
                }

                // Fuzzy splitted extrusion
                if (std::all_of(splitted.begin(), splitted.end(), [](const Algorithm::SplitLineJunction& j) { return j.clipped; })) {
                    // The entire polygon is fuzzified
                    fuzzy_extrusion_line(extrusion->junctions, slice_z, r.first);
                    continue;
                } else {
                    const auto                              current_ext = extrusion->junctions;
                    std::vector<Arachne::ExtrusionJunction> segment;
                    segment.reserve(current_ext.size());
                    extrusion->junctions.clear();

                    const auto fuzzy_current_segment = [&segment, &extrusion, &r, slice_z]() {
                        // Orca: non fuzzy points to isolate fuzzy region
                        const auto front = segment.front();
                        const auto back  = segment.back();

                        fuzzy_extrusion_line(segment, slice_z, r.first, false);
                        // Orca: only add non fuzzy point if it's not in the extrusion closing point.
                        if (!extrusion->junctions.empty() && extrusion->junctions.front().p != front.p) {
                            extrusion->junctions.push_back(front);
                        }
                        extrusion->junctions.insert(extrusion->junctions.end(), segment.begin(), segment.end());
                        // Orca: only add non fuzzy point if it's not in the extrusion closing point.
                        if (!extrusion->junctions.empty() && extrusion->junctions.back().p != front.p) {
                            extrusion->junctions.push_back(back);
                        }
                        segment.clear();
                    };

                    const auto to_ex_junction = [&current_ext](const Algorithm::SplitLineJunction& j) -> Arachne::ExtrusionJunction {
                        Arachne::ExtrusionJunction res = current_ext[j.get_src_index()];
                        if (!j.is_src()) {
                            res.p = j.p;
                        }
                        return res;
                    };

                    for (const auto& p : splitted) {
                        if (p.clipped) {
                            segment.push_back(to_ex_junction(p));
                        } else {
                            if (segment.empty()) {
                                extrusion->junctions.push_back(to_ex_junction(p));
                            } else {
                                segment.push_back(to_ex_junction(p));
                                fuzzy_current_segment();
                            }
                        }
                    }
                    if (!segment.empty()) {
                        fuzzy_current_segment();
                    }

                    //Orca: ensure the loop is closed after fuzzy
                    if (!extrusion->junctions.empty() && extrusion->junctions.front().p != extrusion->junctions.back().p) {
                        extrusion->junctions.back().p = extrusion->junctions.front().p;
                        extrusion->junctions.back().w = extrusion->junctions.front().w;
                    }
                }
            }
        }
    }
}

} // namespace Slic3r::Feature::FuzzySkin
