#ifndef slic3r_SupportParameters_hpp_
#define slic3r_SupportParameters_hpp_

#include <boost/log/trivial.hpp>
#include "../libslic3r.h"
#include "../Flow.hpp"

namespace Slic3r {

// PING(2026-11-11 Eric 裁，牌 c-1111-RAFT-02)：筏層頂面獨立設定，補值之後實際會用的值。
// 三套支撐產生路徑（一般＋樹狀 organic 走 SupportCommon.cpp、樹狀 slim／strong／hybrid 走 TreeSupport.cpp）
// 與切片前的檢查（Print::validate）共用這一份算法，免得各算各的。
// 規則正本＝根 repo `20260604 ORCA客製/計畫_筏層獨立設定_改碼_20261111.html` 第三節。
struct PingRaftTopSettings
{
    // 筏層 2 層以上才有「頂面」可言；只有 1 層時那一層同時是貼床層，照現行以貼床為準，5 鍵不作用。
    bool   active          { false };
    // 密度／線寬／層高任一格不是 0 ⇒ 頂面的線距與流量走新算法。三格全 0 時整段走現行程式，一行都不換。
    bool   custom_flow     { false };
    // 填了密度（一般支撐與樹狀 organic 開支撐熨燙時頂面照現行強制鋪滿，密度那一格不作用，這裡會是 false）。
    bool   density_set     { false };
    // 支撐熨燙強制鋪滿（只有一般支撐與樹狀 organic；樹狀 slim／strong／hybrid 現行沒有這件事）。
    bool   ironing_solid   { false };
    // 介面那支料的噴嘴口徑（頂面是用介面那支料印的）。
    double nozzle_diameter { 0. };
    // 補值後的線寬：有填用填的（% 是噴嘴口徑的幾成），沒填用支撐線寬（跟現行介面流量同一個來源）。
    double width           { 0. };
    // 補值後的層高：有填用填的，沒填用自動值 max(層高, 0.75 × 噴嘴)（跟 Slicing.cpp 同一條式子）。
    double height          { 0. };
    // 鋪滿線距＝線寬 − 層高 × (1 − π/4)，用上面兩個實際值算。≤ 0 代表這組線寬與層高印不出來。
    double spacing         { 0. };
    // 密度 0～1：有填用填的，沒填由「支撐介面間距」換算（線心距＝介面間距＋鋪滿線距）。
    double density         { 1. };

    // 樹狀 slim／strong／hybrid（走 TreeSupport.cpp 那一套）？判法跟 SupportParameters 解析 support_style 的結果一致。
    static bool is_normal_tree(const PrintObjectConfig &object_config)
    {
        if (! is_tree(object_config.support_type.value))
            return false;
        const SupportMaterialStyle style = object_config.support_style.value;
        return style == smsTreeSlim || style == smsTreeStrong || style == smsTreeHybrid;
    }

    static PingRaftTopSettings create(const PrintConfig &print_config, const PrintObjectConfig &object_config)
    {
        PingRaftTopSettings s;
        s.active = object_config.raft_layers.value >= 2;
        if (! s.active)
            return s;
        s.ironing_solid = object_config.support_ironing.value && ! is_normal_tree(object_config);
        s.density_set   = ! s.ironing_solid && object_config.raft_top_density.value > 0.;
        const bool width_set  = object_config.raft_top_line_width.value > 0.;
        const bool height_set = object_config.raft_top_layer_height.value > 0.;
        s.custom_flow = s.density_set || width_set || height_set;
        // support_interface_filament == 0（不換料）時 get_at(size_t(-1)) 會回第 0 支噴嘴，跟現行流量的取法一致。
        s.nozzle_diameter = print_config.nozzle_diameter.get_at(object_config.support_interface_filament.value - 1);
        if (width_set)
            s.width = object_config.raft_top_line_width.get_abs_value(s.nozzle_diameter);
        else {
            const ConfigOptionFloatOrPercent &w = object_config.support_line_width.value > 0. ? object_config.support_line_width : object_config.line_width;
            s.width = (! w.percent && w.value <= 0.) ?
                double(Flow::auto_extrusion_width(frSupportMaterialInterface, float(s.nozzle_diameter))) :
                w.get_abs_value(s.nozzle_diameter);
        }
        s.height  = height_set ? object_config.raft_top_layer_height.value : std::max(object_config.layer_height.value, 0.75 * s.nozzle_diameter);
        s.spacing = s.width - s.height * (1. - 0.25 * PI);
        if (s.ironing_solid)
            s.density = 1.;
        else if (s.density_set)
            s.density = std::min(1., object_config.raft_top_density.value * 0.01);
        else
            s.density = s.spacing > 0. ? std::min(1., s.spacing / (object_config.support_interface_spacing.value + s.spacing)) : 1.;
        return s;
    }
};

// PING(2026-12-26 Eric 裁，牌 c-1226-RAFT-01)：筏層中段（貼床那層以上、頂面以下）獨立設定的補值算法。
// 三套支撐路徑與切片前檢查（Print::validate）都呼叫它。寫法跟上面的 PingRaftTopSettings 一致，差別＝中段是用「支撐」那支料印的。
struct PingRaftMidSettings
{
    // 有沒有中段（貼床以外的底座層至少一層）。沒有中段時四格都不作用。
    bool   active          { false };
    // 密度／線寬／層高任一格有填 ⇒ 中段走新算法。只填速度不算（速度在 GCode.cpp 套）。
    bool   custom_flow     { false };
    // 支撐那支料的噴嘴口徑。
    double nozzle_diameter { 0. };
    // 補值後的線寬：有填用填的（% 是噴嘴口徑的幾成），沒填用支撐線寬（跟現行支撐流量同一個來源）。
    double width           { 0. };
    // 補值後的層高：有填用填的，沒填用自動值 max(層高, 0.75 × 噴嘴)（跟 Slicing.cpp 同一條式子）。
    double height          { 0. };
    // 鋪滿線距＝線寬 − 層高 × (1 − π/4)。≤ 0 代表這組線寬與層高印不出來。
    double spacing         { 0. };
    // 密度 0～1：有填用填的，沒填由「主體圖案線距」換算（線心距＝主體圖案線距＋鋪滿線距）。
    double density         { 1. };

    static PingRaftMidSettings create(const PrintConfig &print_config, const PrintObjectConfig &object_config)
    {
        PingRaftMidSettings s;
        s.active = PingRaftSplit::create(object_config.raft_layers.value, object_config.raft_top_layers.value).mid() > 0;
        if (! s.active)
            return s;
        const bool density_set = object_config.raft_mid_density.value > 0.;
        const bool width_set   = object_config.raft_mid_line_width.value > 0.;
        const bool height_set  = object_config.raft_mid_layer_height.value > 0.;
        s.custom_flow = density_set || width_set || height_set;
        // support_filament == 0（不換料）時 get_at(size_t(-1)) 會回第 0 支噴嘴，跟現行流量的取法一致。
        s.nozzle_diameter = print_config.nozzle_diameter.get_at(object_config.support_filament.value - 1);
        if (width_set)
            s.width = object_config.raft_mid_line_width.get_abs_value(s.nozzle_diameter);
        else {
            const ConfigOptionFloatOrPercent &w = object_config.support_line_width.value > 0. ? object_config.support_line_width : object_config.line_width;
            s.width = (! w.percent && w.value <= 0.) ?
                double(Flow::auto_extrusion_width(frSupportMaterial, float(s.nozzle_diameter))) :
                w.get_abs_value(s.nozzle_diameter);
        }
        s.height  = height_set ? object_config.raft_mid_layer_height.value : std::max(object_config.layer_height.value, 0.75 * s.nozzle_diameter);
        s.spacing = s.width - s.height * (1. - 0.25 * PI);
        if (density_set)
            s.density = std::min(1., object_config.raft_mid_density.value * 0.01);
        else
            s.density = s.spacing > 0. ? std::min(1., s.spacing / (object_config.support_base_pattern_spacing.value + s.spacing)) : 1.;
        return s;
    }
};

struct SupportParameters {
    SupportParameters() = delete;
    SupportParameters(const PrintObject& object)
    {
        const PrintConfig& print_config = object.print()->config();
        const PrintObjectConfig& object_config = object.config();
        const SlicingParameters& slicing_params = object.slicing_parameters();

	    this->soluble_interface = slicing_params.soluble_interface;
	    this->soluble_interface_non_soluble_base =
	        // Zero z-gap between the overhangs and the support interface.
	        slicing_params.soluble_interface &&
	        // Interface extruder soluble.
	        object_config.support_interface_filament.value > 0 && print_config.filament_soluble.get_at(object_config.support_interface_filament.value - 1) &&
	        // Base extruder: Either "print with active extruder" not soluble.
	        (object_config.support_filament.value == 0 || ! print_config.filament_soluble.get_at(object_config.support_filament.value - 1));

	    {
	        this->num_top_interface_layers    = std::max(0, object_config.support_interface_top_layers.value);
	        this->num_bottom_interface_layers = object_config.support_interface_bottom_layers < 0 ? 
	            num_top_interface_layers : object_config.support_interface_bottom_layers;
	        this->has_top_contacts              = num_top_interface_layers    > 0;
	        this->has_bottom_contacts           = num_bottom_interface_layers > 0;
	        if (this->soluble_interface_non_soluble_base) {
	            // Try to support soluble dense interfaces with non-soluble dense interfaces.
	            this->num_top_base_interface_layers    = size_t(std::min(int(num_top_interface_layers) / 2, 2));
	            this->num_bottom_base_interface_layers = size_t(std::min(int(num_bottom_interface_layers) / 2, 2));
	        } else {
                // BBS: if support interface and support base do not use the same filament, add a base layer to improve their adhesion
                // Note: support materials (such as Supp.W) can't be used as support base now, so support interface and base are still using different filaments even if
                // support_filament==0
                bool differnt_support_interface_filament = object_config.support_interface_filament != 0 &&
                                                           object_config.support_interface_filament != object_config.support_filament;
                this->num_top_base_interface_layers    = differnt_support_interface_filament ? 1 : 0;
                this->num_bottom_base_interface_layers       = differnt_support_interface_filament ? 1 : 0;
	        }
	    }
        this->first_layer_flow = Slic3r::support_material_1st_layer_flow(&object, float(slicing_params.first_print_layer_height));
        // PING(2026-11-12 Eric 裁，牌 c-1112-RAFT-04)：有筏層時，筏層第一層（貼床那層）的線寬與密度可以自己設；0＝沿用現行。
        // 有筏層時 first_layer_flow 只用在筏層第一層（支撐柱都從筏層上面長），所以直接換掉它；沒筏層時一律不動。
        this->ping_raft_bottom_density = object_config.raft_first_layer_density.value * 0.01;
        if (object_config.raft_layers.value > 0) {
            if (object_config.raft_bottom_line_width.value > 0.)
                this->first_layer_flow = Flow::new_from_config_width(
                    frSupportMaterial, object_config.raft_bottom_line_width,
                    float(print_config.nozzle_diameter.get_at(object_config.support_filament - 1)),
                    float(slicing_params.first_print_layer_height));
            if (object_config.raft_bottom_density.value > 0.)
                this->ping_raft_bottom_density = std::min(1., object_config.raft_bottom_density.value * 0.01);
        }
        this->support_material_flow = Slic3r::support_material_flow(&object, float(slicing_params.layer_height));
        this->support_material_interface_flow = Slic3r::support_material_interface_flow(&object, float(slicing_params.layer_height));
    	this->raft_interface_flow                = support_material_interface_flow;

        this->ironing = object_config.support_ironing;
        this->ironing_flow = support_material_interface_flow.with_height(support_material_interface_flow.height() * 0.01 * object_config.support_ironing_flow.value);
        this->ironing_spacing = object_config.support_ironing_spacing;
        this->ironing_pattern = object_config.support_ironing_pattern;

        // Calculate a minimum support layer height as a minimum over all extruders, but not smaller than 10um.
        this->support_layer_height_min = scaled<coord_t>(0.01);
        for (auto lh : print_config.min_layer_height.values)
            this->support_layer_height_min = std::min(this->support_layer_height_min, std::max(0.01, lh));
        for (auto layer : object.layers())
            this->support_layer_height_min = std::min(this->support_layer_height_min, std::max(0.01, layer->height));
        
        if (object_config.support_interface_top_layers.value == 0) {
            // No interface layers allowed, print everything with the base support pattern.
            this->support_material_interface_flow = this->support_material_flow;
        }
        
        // Evaluate the XY gap between the object outer perimeters and the support structures.
        // Evaluate the XY gap between the object outer perimeters and the support structures.
        coordf_t external_perimeter_width = 0.;
        coordf_t bridge_flow_ratio = 0;
        for (size_t region_id = 0; region_id < object.num_printing_regions(); ++ region_id) {
            const PrintRegion &region = object.printing_region(region_id);
            external_perimeter_width = std::max(external_perimeter_width, coordf_t(region.flow(object, frExternalPerimeter, slicing_params.layer_height).width()));
            bridge_flow_ratio += region.config().bridge_flow;
        }
        this->gap_xy = object_config.support_object_xy_distance.value;
        this->gap_xy_first_layer = object_config.support_object_first_layer_gap.value;
        bridge_flow_ratio /= object.num_printing_regions();

        this->support_material_bottom_interface_flow = slicing_params.soluble_interface || !object_config.thick_bridges ?
            this->support_material_interface_flow.with_flow_ratio(bridge_flow_ratio) :
            Flow::bridging_flow(bridge_flow_ratio * this->support_material_interface_flow.nozzle_diameter(), this->support_material_interface_flow.nozzle_diameter());
        
        this->can_merge_support_regions = object_config.support_filament.value == object_config.support_interface_filament.value;
        if (!this->can_merge_support_regions && (object_config.support_filament.value == 0 || object_config.support_interface_filament.value == 0)) {
            // One of the support extruders is of "don't care" type.
            auto object_extruders = object.object_extruders();
            if (object_extruders.size() == 1 &&
                *object_extruders.begin() == std::max<unsigned int>(object_config.support_filament.value, object_config.support_interface_filament.value))
                // Object is printed with the same extruder as the support.
                this->can_merge_support_regions = true;
        }


        this->base_angle = Geometry::deg2rad(float(object_config.support_angle.value));
        this->interface_angle = Geometry::deg2rad(float(object_config.support_angle.value + 90.));
        // Orca: Force solid support interface when using support ironing
        this->interface_spacing = (this->ironing ? 0 : object_config.support_interface_spacing.value) + this->support_material_interface_flow.spacing();
        this->interface_density = std::min(1., this->support_material_interface_flow.spacing() / this->interface_spacing);
        // Orca: Force solid support interface when using support ironing
        double raft_interface_spacing = (this->ironing ? 0 : object_config.support_interface_spacing.value) + this->raft_interface_flow.spacing();
        this->raft_interface_density = std::min(1., this->raft_interface_flow.spacing() / raft_interface_spacing);
        this->support_spacing = object_config.support_base_pattern_spacing.value + this->support_material_flow.spacing();
        this->support_density = std::min(1., this->support_material_flow.spacing() / this->support_spacing);
        if (object_config.support_interface_top_layers.value == 0) {
            // No interface layers allowed, print everything with the base support pattern.
            this->interface_spacing = this->support_spacing;
            this->interface_density = this->support_density;
        }

        SupportMaterialPattern  support_pattern = object_config.support_base_pattern;
        this->with_sheath = object_config.tree_support_wall_count > 0;
        this->base_fill_pattern =
            support_pattern == smpHoneycomb ? ipHoneycomb :
            this->support_density > 0.95 || this->with_sheath ? ipRectilinear : ipSupportBase;
        this->interface_fill_pattern = (this->interface_density > 0.95 ? ipRectilinear : ipSupportBase);
        this->raft_interface_fill_pattern = this->raft_interface_density > 0.95 ? ipRectilinear : ipSupportBase;
        if (object_config.support_interface_pattern == smipGrid)
            this->contact_fill_pattern = ipGrid;
        else if (object_config.support_interface_pattern == smipRectilinearInterlaced)
            this->contact_fill_pattern = ipRectilinear;
        else
            this->contact_fill_pattern =
            (object_config.support_interface_pattern == smipAuto && slicing_params.soluble_interface) ||
            object_config.support_interface_pattern == smipConcentric ?
            ipConcentric :
            (this->interface_density > 0.95 ? ipRectilinear : ipSupportBase);

        this->raft_angle_1st_layer  = 0.f;
        this->raft_angle_base       = 0.f;
        this->raft_angle_interface  = 0.f;
        if (slicing_params.base_raft_layers > 1) {
            // PING(c-1226-RAFT-01)：頂面層數可以自己填，3 層也可能是底 2＋頂 1（原本自動分配時底 2 以上一定是 4 層以上）。
            assert(slicing_params.raft_layers() >= 3);
            // There are all raft layer types (1st layer, base, interface & contact layers) available.
            this->raft_angle_1st_layer  = this->interface_angle;
            this->raft_angle_base       = this->base_angle;
            this->raft_angle_interface  = this->interface_angle;
            // PING(c-1226-RAFT-01)：底 2 層以上、頂面只有 1 層是自己填頂面層數才會出現的組合。那一層只有接觸層，
            // 編號從 1 起算（見 generate_support_layers 的 this_layer_contacts_only），所以也要多轉 90°，本體坐的那層方向才會跟其他層數一致。
            if ((slicing_params.interface_raft_layers & 1) == 0 || slicing_params.interface_raft_layers == 1)
                // Allign the 1st raft interface layer so that the object 1st layer is hatched perpendicularly to the raft contact interface.
                this->raft_angle_interface += float(0.5 * M_PI);
        } else if (slicing_params.base_raft_layers == 1 || slicing_params.interface_raft_layers > 1) {
            // 1st layer, interface & contact layers available.
            this->raft_angle_1st_layer  = this->base_angle;
            this->raft_angle_interface  = this->interface_angle + 0.5 * M_PI;
            // PING(c-1226-RAFT-01)：底 1＋頂 3 層以上只有自己填頂面層數才會出現。照上面那一支的規則，
            // 頂面層數是奇數時不多轉 90°，本體坐的那層方向才會跟其他層數一致。2、3 層的舊組合算出來不變。
            if (slicing_params.interface_raft_layers >= 3 && (slicing_params.interface_raft_layers & 1) == 1)
                this->raft_angle_interface = this->interface_angle;
        } else if (slicing_params.interface_raft_layers == 1) {
            // Only the contact raft layer is non-empty, which will be printed as the 1st layer.
            assert(slicing_params.base_raft_layers == 0);
            assert(slicing_params.interface_raft_layers == 1);
            assert(slicing_params.raft_layers() == 1);
            this->raft_angle_1st_layer = float(0.5 * M_PI);
            this->raft_angle_interface = this->raft_angle_1st_layer;
        } else {
            // No raft.
            assert(slicing_params.base_raft_layers == 0);
            assert(slicing_params.interface_raft_layers == 0);
            assert(slicing_params.raft_layers() == 0);
        }

	    const auto     nozzle_diameter = print_config.nozzle_diameter.get_at(object_config.support_interface_filament - 1);
        const coordf_t extrusion_width = object_config.line_width.get_abs_value(nozzle_diameter);
        support_extrusion_width        = object_config.support_line_width.get_abs_value(nozzle_diameter);
        support_extrusion_width        = support_extrusion_width > 0 ? support_extrusion_width : extrusion_width;

        independent_layer_height = print_config.independent_support_layer_height;

        // force double walls everywhere if wall count is larger than 1        
        tree_branch_diameter_double_wall_area_scaled = object_config.tree_support_wall_count.value > 1  ? 0.1 :
                                                       object_config.tree_support_wall_count.value == 0 ? 0.25 * sqr(scaled<double>(5.0)) * M_PI :
                                                                                                          std::numeric_limits<double>::max();

        // PING(c-1111-RAFT-02)：筏層頂面獨立設定。預設（5 鍵全 0／不勾）時下面三個旗標都是 false，
        // 產生路徑整段走現行程式；ping_raft_top_* 這幾個值只有旗標為 true 時才會被讀。
        this->ping_raft_top = PingRaftTopSettings::create(print_config, object_config);
        this->ping_raft_top_perpendicular = false;
        this->ping_raft_top_contact_angle = 0.f;
        // PING(c-1112-RAFT-04)：垂直固定生效（Eric 11-12「一定要勾」），不再讀 raft_top_perpendicular。
        if (this->ping_raft_top.active) {
            // 讀本體第一層底面「實際用的」方向再轉 90°，不重算（旋轉模板裡可以有隨機）。
            // 讀不到（填充還沒算、底面不是直線類圖樣、第一層沒有底面填充）就照現行算法。
            float direction = 0.f;
            if (object.ping_raft_top_reference_direction(direction)) {
                this->ping_raft_top_perpendicular = true;
                this->ping_raft_top_contact_angle = direction + float(0.5 * M_PI);
            }
        }
        this->ping_raft_top_density = this->ping_raft_top.custom_flow ? this->ping_raft_top.density : double(this->raft_interface_density);
        // 填了密度或垂直生效 ⇒ 頂面用直線圖樣，不再跟「支撐介面圖樣」走。直線圖樣的選法沿用現行：鋪滿用 ipRectilinear，疏的用 ipSupportBase。
        this->ping_raft_top_straight = this->ping_raft_top.density_set || this->ping_raft_top_perpendicular;
        this->ping_raft_top_fill_pattern = this->ping_raft_top_density > 0.95 ? ipRectilinear : ipSupportBase;

        // PING(c-1226-RAFT-01)：筏層中段獨立設定。四格全 0 時 custom_flow＝false，產生路徑整段走現行程式。
        this->ping_raft_mid = PingRaftMidSettings::create(print_config, object_config);

        support_style = object_config.support_style;
        if (support_style != smsDefault) {
            if ((support_style == smsSnug || support_style == smsGrid) && is_tree(object_config.support_type)) support_style = smsDefault;
            if ((support_style == smsTreeSlim || support_style == smsTreeStrong || support_style == smsTreeHybrid || support_style == smsTreeOrganic) &&
                !is_tree(object_config.support_type))
                support_style = smsDefault;
        }
        if (support_style == smsDefault) {
            if (is_tree(object_config.support_type)) {
                // Orca: use organic as default
                support_style = smsTreeOrganic;
            } else {
                support_style = smsGrid;
            }
        }
    }
	// Both top / bottom contacts and interfaces are soluble.
    bool                    soluble_interface;
    // Support contact & interface are soluble, but support base is non-soluble.
    bool                    soluble_interface_non_soluble_base;

    // Is there at least a top contact layer extruded above support base?
    bool                    has_top_contacts;
    // Is there at least a bottom contact layer extruded below support base?
    bool                    has_bottom_contacts;
    // Number of top interface layers without counting the contact layer.
    size_t                  num_top_interface_layers;
    // Number of bottom interface layers without counting the contact layer.
    size_t                  num_bottom_interface_layers;
    // Number of top base interface layers. Zero if not soluble_interface_non_soluble_base.
    size_t                  num_top_base_interface_layers;
    // Number of bottom base interface layers. Zero if not soluble_interface_non_soluble_base.
    size_t                  num_bottom_base_interface_layers;

    bool                    has_contacts() const { return this->has_top_contacts || this->has_bottom_contacts; }
    bool                    has_interfaces() const { return this->num_top_interface_layers + this->num_bottom_interface_layers > 0; }
    bool                    has_base_interfaces() const { return this->num_top_base_interface_layers + this->num_bottom_base_interface_layers > 0; }
    size_t                  num_top_interface_layers_only() const { return this->num_top_interface_layers - this->num_top_base_interface_layers; }
    size_t                  num_bottom_interface_layers_only() const { return this->num_bottom_interface_layers - this->num_bottom_base_interface_layers; }

	// Flow at the 1st print layer.
	Flow 					first_layer_flow;
	// Flow at the support base (neither top, nor bottom interface).
	// Also flow at the raft base with the exception of raft interface and contact layers.
	Flow 					support_material_flow;
	// Flow at the top interface and contact layers.
	Flow 					support_material_interface_flow;
	// Flow at the bottom interfaces and contacts.
	Flow 					support_material_bottom_interface_flow;
	// Flow at raft inteface & contact layers.
	Flow    				raft_interface_flow;
    coordf_t support_extrusion_width;
	// Is merging of regions allowed? Could the interface & base support regions be printed with the same extruder?
	bool 					can_merge_support_regions;

    coordf_t 				support_layer_height_min;
//	coordf_t				support_layer_height_max;

    coordf_t	gap_xy;
    coordf_t	gap_xy_first_layer;

    float    				base_angle;
    float    				interface_angle;
    coordf_t 				interface_spacing;
    coordf_t				support_expansion=0;
    // Density of the top / bottom interface and contact layers.
    coordf_t 				interface_density;
    // Density of the raft interface and contact layers.
    coordf_t 				raft_interface_density;
    coordf_t 				support_spacing;
    // Density of the base support layers.
    coordf_t 				support_density;
    SupportMaterialStyle    support_style = smsDefault;

    // Pattern of the sparse infill including sparse raft layers.
    InfillPattern           base_fill_pattern;
    // Pattern of the top / bottom interface and contact layers.
    InfillPattern           interface_fill_pattern;
    // Pattern of the raft interface and contact layers.
    InfillPattern           raft_interface_fill_pattern;
    // Pattern of the contact layers.
    InfillPattern 			contact_fill_pattern;
    // Shall the sparse (base) layers be printed with a single perimeter line (sheath) for robustness?
    bool                    with_sheath;
    // Branches of organic supports with area larger than this threshold will be extruded with double lines.
    double                  tree_branch_diameter_double_wall_area_scaled = 0.25 * sqr(scaled<double>(5.0)) * M_PI;;

    float 					raft_angle_1st_layer;
    float 					raft_angle_base;
    float 					raft_angle_interface;

    // Produce a raft interface angle for a given SupportLayer::interface_id()
    float 					raft_interface_angle(size_t interface_id) const 
    	{ return this->raft_angle_interface + ((interface_id & 1) ? float(- M_PI / 4.) : float(+ M_PI / 4.)); }

    // PING(c-1111-RAFT-02)：筏層頂面獨立設定（說明見上面 PingRaftTopSettings 與建構子裡那一段）。
    PingRaftTopSettings     ping_raft_top;
    // 頂面實際用的密度：走新算法用補值後的，否則＝raft_interface_density。
    double                  ping_raft_top_density { 1. };
    // 頂面改用直線圖樣（填了密度或垂直生效）。
    bool                    ping_raft_top_straight { false };
    InfillPattern           ping_raft_top_fill_pattern { ipRectilinear };
    // 勾了垂直而且讀得到本體第一層的方向。
    bool                    ping_raft_top_perpendicular { false };
    // PING(c-1112-RAFT-04)：筏層第一層的密度（0～1）。有筏層而且填了 raft_bottom_density 用它，否則＝支撐首層密度。
    double                  ping_raft_bottom_density { 1. };
    // 本體坐的那一層（筏層最上面那層）的角度＝本體第一層底面方向＋90°。
    float                   ping_raft_top_contact_angle { 0.f };
    // 頂面要不要另開填充器、走另一條路（新算法或垂直生效）。false＝整段走現行程式。
    bool                    ping_raft_top_own_path() const { return this->ping_raft_top.custom_flow || this->ping_raft_top_perpendicular; }
    // 垂直生效時筏層頂面各層的角度：最上面那層＝contact_angle，往下每層交錯 90°。
    // layers_below_contact＝這一層在本體坐的那層下面第幾層（0＝本體坐的那層）。只給筏層用，一般支撐介面不經過這裡。
    float                   ping_raft_top_angle(size_t layers_below_contact) const
        { return this->ping_raft_top_contact_angle + ((layers_below_contact & 1) ? float(0.5 * M_PI) : 0.f); }
    // 走新算法時某一層頂面的流量：線寬用補值後的、層高用這一層實際的層高、噴嘴用介面那支料的。
    Flow                    ping_raft_top_flow(double layer_height) const
        { return Flow(float(this->ping_raft_top.width), float(layer_height), float(this->ping_raft_top.nozzle_diameter)); }

    // PING(c-1226-RAFT-01)：筏層中段獨立設定（說明見上面 PingRaftMidSettings）。
    PingRaftMidSettings     ping_raft_mid;
    // 中段走新算法時的流量：線寬用補值後的、層高用這一層實際的層高、噴嘴用支撐那支料的。
    Flow                    ping_raft_mid_flow(double layer_height) const
        { return Flow(float(this->ping_raft_mid.width), float(layer_height), float(this->ping_raft_mid.nozzle_diameter)); }
    // 中段走新算法時的角度：從頂面最下面那層接著往下，每層轉 90°，相鄰兩層不平行。
    // lowest_top_angle＝垂直沒生效時頂面最下面那層的角度（一般支撐與樹狀兩套算法不同，由呼叫端給）。
    float                   ping_raft_mid_angle(size_t layer_id, const SlicingParameters &slicing_params, float lowest_top_angle) const
    {
        assert(layer_id > 0 && layer_id < slicing_params.base_raft_layers);
        if (this->ping_raft_top_perpendicular)
            return this->ping_raft_top_angle(slicing_params.raft_layers() - 1 - layer_id);
        return lowest_top_angle + (((slicing_params.base_raft_layers - layer_id) & 1) ? float(0.5 * M_PI) : 0.f);
    }
		
    bool independent_layer_height = false;
    const double thresh_big_overhang = Slic3r::sqr(scale_(10));

	bool          ironing;
    Flow          ironing_flow; // Flow at the interface ironing.
    InfillPattern ironing_pattern;
    float         ironing_spacing;
};

} // namespace Slic3r

#endif /* slic3r_SupportParameters_hpp_ */
