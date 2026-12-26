#include <catch2/catch_all.hpp>

#include <cmath>

#include "libslic3r/Arrange.hpp"

using namespace Slic3r;
using namespace Slic3r::arrangement;

// PING #122: machine profiles used to carry best_object_pos = 0,0, which means "the corner of the bounding box of
// the bed". On a round bed that corner is off the bed, and auto arrange moved the model there.

static Points round_bed(double radius)
{
    Points pts;
    for (int i = 0; i < 72; ++i) {
        const double a = 2. * PI * i / 72;
        pts.emplace_back(scaled(radius * std::cos(a)), scaled(radius * std::sin(a)));
    }
    return pts;
}

static Points square_bed(double size)
{
    return { Point(scaled(0.), scaled(0.)), Point(scaled(size), scaled(0.)), Point(scaled(size), scaled(size)), Point(scaled(0.), scaled(size)) };
}

static ExPolygon arrange_one_square(const Points &bed, const Vec2d &align_center)
{
    const double h = 10.;
    ArrangePolygon item;
    item.poly = ExPolygon(Polygon(Points{ Point(scaled(-h), scaled(-h)), Point(scaled(h), scaled(-h)), Point(scaled(h), scaled(h)), Point(scaled(-h), scaled(h)) }));
    item.extrude_ids = { 1 };
    item.bed_idx     = 0;

    ArrangeParams params;
    params.align_center  = align_center;
    params.progressind   = [](unsigned, std::string) {};
    params.stopcondition = []() { return false; };

    // The same steps as ArrangeJob::process(): the bed is shrunk by the skirt distance, which makes a round bed not round.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    Pointfs area;
    for (const Point &pt : bed)
        area.emplace_back(unscale(pt));
    config.set_key_value("printable_area", new ConfigOptionPoints(area));
    config.set_key_value("skirt_loops", new ConfigOptionInt(1));
    config.set_key_value("skirt_distance", new ConfigOptionFloat(2.));

    ArrangePolygons items{ item };
    update_arrange_params(params, &config, items);
    update_selected_items_inflation(items, &config, params);
    arrange(items, {}, get_shrink_bedpts(&config, params), params);

    REQUIRE(items.front().bed_idx == 0);
    return items.front().transformed_poly();
}

static bool is_on_bed(const ExPolygon &item, const Points &bed)
{
    const Polygon bed_poly(bed);
    for (const Point &pt : item.contour.points)
        if (!bed_poly.contains(pt))
            return false;
    return true;
}

TEST_CASE("Arrange keeps the model on a round bed", "[Arrange][PING]")
{
    const Points bed = round_bed(150.);

    SECTION("preferred position at the bed center") {
        REQUIRE(is_on_bed(arrange_one_square(bed, Vec2d(0.5, 0.5)), bed));
    }
    SECTION("preferred position off the bed falls back to the center") {
        const ExPolygon item = arrange_one_square(bed, Vec2d(0., 0.));
        REQUIRE(is_on_bed(item, bed));
        const Point center = get_extents(item).center();
        REQUIRE(std::abs(unscale<double>(center.x())) < 0.1);
        REQUIRE(std::abs(unscale<double>(center.y())) < 0.1);
    }
    SECTION("preferred position on the bed is still respected") {
        const Point center = get_extents(arrange_one_square(bed, Vec2d(0.25, 0.5))).center();
        REQUIRE(unscale<double>(center.x()) < -60.);
        REQUIRE(std::abs(unscale<double>(center.y())) < 0.1);
    }
}

TEST_CASE("Arrange still accepts a corner position on a rectangular bed", "[Arrange][PING]")
{
    const Points bed    = square_bed(300.);
    const Point  center = get_extents(arrange_one_square(bed, Vec2d(0., 0.))).center();
    REQUIRE(unscale<double>(center.x()) < 20.);
    REQUIRE(unscale<double>(center.y()) < 20.);
}
