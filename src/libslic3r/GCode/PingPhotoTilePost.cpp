// PING 照片磚：切片後的 G-code 收尾。規格見 PingPhotoTilePost.hpp 檔頭。

#include "PingPhotoTilePost.hpp"
#include "PingDeltaReach.hpp"
#include "PingCycleTower.hpp"   // collect_photo_parts（名冊收集，全專案共用）

#include "../Layer.hpp"
#include "../Print.hpp"
#include "../PrintConfig.hpp"
#include "../Utils.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <vector>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

namespace Slic3r {

namespace {
// 全庫既有慣例。改判準＝改這幾行，不要散在各處。
const char* MIXING_MARKER     = "同進";
const char* PHOTO_TILE_MARKER = "同進照片磚";
const char* CLASSIC_PREFIX    = "DUAL";

/* 合法口徑集合＝現行五台照片磚機的全集（FD300 0.4/0.6；FF800 0.4/0.6/1.0）。
   為什麼要限：Codex #10 指出原本只要機型名帶 marker 就算數，連家族空、口徑亂七八糟的
   preset 都會被判成照片磚機——生成參數是 f(口徑)，認錯口徑等於默默產錯磚。
   ⚠ 日後新增照片磚機口徑＝在這裡加一個值；沒加會在 reject_reason 顯性寫出來（不靜默消失）。 */
const double LEGAL_NOZZLES[] = { 0.4, 0.6, 1.0 };

bool nozzle_is_legal(double mm)
{
    for (double v : LEGAL_NOZZLES)
        if (std::fabs(mm - v) < 1e-6) return true;
    return false;
}
} // namespace

PhotoTileCapability photo_tile_capability_of_config(const DynamicPrintConfig& config,
                                                   const std::string& preset_name)
{
    PhotoTileCapability cap;
    cap.preset_name = preset_name;

    const ConfigOptionString* pm = config.option<ConfigOptionString>("printer_model");
    if (pm == nullptr) return cap;
    cap.printer_model = pm->value;

    cap.is_mixing  = pm->value.find(MIXING_MARKER) != std::string::npos;
    cap.has_photo_tile_marker = pm->value.find(PHOTO_TILE_MARKER) != std::string::npos;
    cap.is_classic = pm->value.rfind(CLASSIC_PREFIX, 0) == 0;
    // 家族：FD＝雙料同進（M6051）／FF＝四料同進（M6052）。與自動選機同準。
    if (pm->value.rfind("FD", 0) == 0)      { cap.family = "FD"; cap.mode = "dual"; }
    else if (pm->value.rfind("FF", 0) == 0) { cap.family = "FF"; cap.mode = "quad"; }

    // effective nozzle：以機器實際噴嘴為準（C-0 §1：生成不再讀面板選的口徑）。
    if (const auto* nd = config.option<ConfigOptionFloats>("nozzle_diameter"))
        if (!nd->values.empty())
            cap.nozzle_mm = nd->values.front();
    // 後備：某些 preset 只有 printer_variant（字串口徑）時仍給得出值
    if (cap.nozzle_mm <= 0.0)
        if (const auto* pv = config.option<ConfigOptionString>("printer_variant"))
            try { cap.nozzle_mm = std::stod(pv->value); } catch (...) {}

    if (!cap.has_photo_tile_marker)
        return cap;                                    // 連 marker 都沒有＝不是照片磚機，不必給理由

    // 有 marker 之後，家族與口徑都必須合法才算數（Codex #10）
    if (cap.family.empty()) {
        cap.reject_reason = "機型名帶「同進照片磚」但家族不是 FD／FF（無法決定 M6051／M6052）";
        return cap;
    }
    if (cap.is_classic) {
        cap.reject_reason = "Classic 前代（Marlin 韌體）不支援照片磚";
        return cap;
    }
    if (!nozzle_is_legal(cap.nozzle_mm)) {
        cap.reject_reason = "口徑 " + std::to_string(cap.nozzle_mm) + " 不在合法集合 {0.4, 0.6, 1.0}";
        return cap;
    }
    cap.is_photo_tile = true;
    return cap;
}

namespace PingPhotoPost {

// ---- PING `#353` 丙：回抽態的 SET_RETRACTION／混色指令一律延到 G11 之後 ----
// （Eric 2026-09-09 裁 SET_RETRACTION，PM 交辦 x-0909-PM-01；2026-09-10 擴到 M6051／M6052，牌 c-0910-WT-10）
// 為什麼放在這層而不是 GCode.cpp::set_extruder：判準是「**任何時刻** 不得出現在 G10..G11 之間」，
// 而 SET_RETRACTION 來自 profile 的 filament_start_gcode 樣板、混色 M605x 則由照片磚後處理逐層插，
// 兩者都可能從多個地方發出 ⇒ 只有全檔掃描保證得了。
// 純 worker thread 上執行（同上面兩支）。天然冪等：跑完就沒有受管指令落在 G10..G11 之間，再跑一次延後 0 行。
bool defer_in_retract_state_file(const std::string& gcode_path)
{
	try {
		std::string gcode;
		{
			boost::nowide::ifstream ifs(gcode_path.c_str(), std::ios::binary);
			if (!ifs) { BOOST_LOG_TRIVIAL(error) << "PING defer in-retract cmds: cannot open " << gcode_path; return false; }
			std::stringstream ss;
			ss << ifs.rdbuf();
			gcode = ss.str();
		}
		std::string out;
		PingMix::DeferSetRetractionStats st;
		PingMix::defer_in_retract_state(gcode, out, &st);
		BOOST_LOG_TRIVIAL(info) << "PING defer in-retract cmds: SET_RETRACTION=" << st.deferred
		                        << " M605x=" << st.deferred_mix << " dropped=" << st.dropped;
		// 照片磚兩圈塔（規格 §12 R12-13）：要在上面延後完、G11 與 M605x 的前後位置定了之後才補停頓
		std::string flushed;
		const int pauses = PingMix::flush_unretract_before_mix(out, flushed);
		if (pauses > 0) {
			out.swap(flushed);
			BOOST_LOG_TRIVIAL(info) << "PING two-lap tower: pauses before ratio change=" << pauses;
		}
		if (st.deferred == 0 && st.deferred_mix == 0 && st.dropped == 0 && pauses == 0)
			return true;                // 沒有一行需要動 ⇒ 不重寫檔（連時間戳都不動）
		boost::nowide::ofstream ofs(gcode_path.c_str(), std::ios::binary | std::ios::trunc);
		if (!ofs) { BOOST_LOG_TRIVIAL(error) << "PING defer in-retract cmds: cannot write " << gcode_path; return false; }
		ofs << out;
		ofs.close();
		return !ofs.fail();
	} catch (const std::exception& e) {
		BOOST_LOG_TRIVIAL(error) << "PING defer in-retract cmds: failed: " << e.what();
	}
	return false;
}

// ---- PING 照片磚：多零件 3MF 的 T→M605x 後處理（與上面混色曲線互斥）----
// 原型（照片磚_原型_彩色模擬_v1.html）輸出的 3MF：每零件名稱自帶配比
//（"零件色N A70 B30 C0 D0" / "零件色N S0.72"）＋ part metadata extruder=n。
// 切片器在零件交界產 Tn 換料指令，但同進混色機沒有第 n 支實體工具——
// 這裡把每個 Tn 換成該零件的 M6052/M6051，混色靠韌體 M605x。
// 蒐集規則（全有全無，避免誤傷一般專案）：模型「所有」列印零件的名稱都解析得出
// 配比、且 ≥2 件才成立。完全無配方＝普通專案；只有部分配方／漏指派＝髒照片磚，停止後處理而不套用其他混色曲線。
// 名冊怎麼收（含「角落固定塊不進名冊」）＝`PingCycle::collect_photo_parts`，三處呼叫點共用同一支。
PingMix::PhotoPaletteStatus collect_palette(const Print& print, std::map<int, std::string>& palette)
{
    std::vector<PingMix::PhotoPartAssignment> parts;
    PingCycle::collect_photo_parts(print.model(), parts);

    PingMix::PhotoPalette parsed;
    std::string           reason;
    const auto status = PingMix::collect_photo_palette(parts, parsed, reason);
    if (status == PingMix::PhotoPaletteStatus::Invalid)
        BOOST_LOG_TRIVIAL(warning) << "PING photo-tile: invalid material assignments: " << reason;
    if (status != PingMix::PhotoPaletteStatus::Valid) {
        palette.clear();
        return status;
    }
    palette = std::move(parsed.recipes);
    return PingMix::PhotoPaletteStatus::Valid;
}

// 純 worker thread 上執行（同 ping_apply_color_mix）。天然冪等：換過的行不再是 T 開頭，
// 重匯出時 count=0、不重寫檔——不需要 .pingorig 備份機制（配比隨模型走、不會中途改）。
// restore_pristine＝先還原同一次開啟期間留下的 .pingorig（只有視窗版的暫存檔會有；命令列寫的是使用者指定的資料夾，不得碰別人的檔）。
static ApplyStatus apply_photo_tile_impl(const std::string& gcode_path, const DynamicPrintConfig& config,
                                         const std::map<int, std::string>& palette, std::string* why, bool restore_pristine)
{
    auto refuse = [why](const std::string& reason) { if (why) *why = reason; return ApplyStatus::Refused; };
    auto fail   = [why](const std::string& reason) { if (why) *why = reason; return ApplyStatus::Failed; };
    if (palette.empty())
        return refuse("empty palette");
    /* 判定一律走 PhotoTileCapability（單一來源，2026-08-01 Codex #10）——
       這裡原本自己 find("同進")／rfind("DUAL")／rfind("FF")，與 GUI 那邊各判各的，
       判準一漂移就會出現「側卡認得、後處理不認得」的鬼故事。 */
    const PhotoTileCapability cap = photo_tile_capability_of_config(config);
    const std::string& printer_model = cap.printer_model;
    if (!cap.is_mixing) {
        BOOST_LOG_TRIVIAL(warning) << "PING photo-tile: palette present but printer '" << printer_model
                                   << "' is not a mixing (tongjin) machine; gcode untouched";
        return refuse("printer '" + printer_model + "' is not a mixing machine");
    }
    // Classic 前代 DUAL 同進（Marlin 韌體）不支援照片磚後處理——palette 只產 M6051/M6052、
    // 前代韌體不認。寧可留 Tn 顯性報錯，不默默下錯指令（同下方機型×配比互驗原則）。
    if (cap.is_classic) {
        BOOST_LOG_TRIVIAL(error) << "PING photo-tile: printer '" << printer_model
                                 << "' is a Classic (Marlin) machine; photo-tile unsupported; gcode untouched";
        return refuse("printer '" + printer_model + "' does not support photo tiles");
    }
    // 機型×配比互驗：FF（四進一出）↔M6052、FD↔M6051。開錯機型寧可不動——
    // 留著 Tn 讓韌體顯性報錯，勝過默默下錯混色指令。
    const bool is_quad_machine = (cap.mode == "quad");
    for (const auto& kv : palette) {
        const bool is_quad_cmd = kv.second.compare(0, 5, "M6052") == 0;
        if (is_quad_cmd != is_quad_machine) {
            BOOST_LOG_TRIVIAL(error) << "PING photo-tile: recipe kind (" << (is_quad_cmd ? "M6052" : "M6051")
                                     << ") does not match printer '" << printer_model << "'; gcode untouched";
            return refuse("recipe kind does not match printer '" + printer_model + "'");
        }
    }
    // filament 數守衛：切片引擎會把超出 filament 數的零件 extruder 夾回 1
    //（PrintObject clamp_exturder_to_default）→ 那些零件實際以 T0 切出、吃到錯配比。
    // 配方數 > filament 數＝使用者忘了把線材「+」到零件數 → 不動 gcode、記 error（寧可顯性失敗）。
    {
        const ConfigOptionFloats* fd = config.option<ConfigOptionFloats>("filament_diameter");
        const size_t filament_count = fd != nullptr ? fd->values.size() : 0;
        const int max_tool = palette.rbegin()->first;   // std::map 有序，最大工具號在尾
        if (max_tool >= (int)filament_count) {
            BOOST_LOG_TRIVIAL(error) << "PING photo-tile: palette needs tool T" << max_tool
                                     << " but only " << filament_count
                                     << " filaments configured; add filaments to match part count. Gcode untouched";
            return refuse("not enough filaments for the number of tile parts");
        }
    }
    try {
        // 同 session 由混色專案改名而來的殘留 .pingorig（曲線已插碼的 temp 備份）→ 先還原原始檔
        // 再做照片磚替換，避免疊在曲線碼上雙重處理
        const std::string pristine_path = gcode_path + ".pingorig";
        if (restore_pristine && boost::filesystem::exists(pristine_path)) {
            std::string err;
            if (copy_file(pristine_path, gcode_path, err) != CopyFileResult::SUCCESS) {
                BOOST_LOG_TRIVIAL(error) << "PING photo-tile: restore pristine failed: " << err;
                return fail("restore pristine failed: " + err); // 還原不了就不動（安全優先）
            }
            boost::filesystem::remove(pristine_path);
        }
        std::string gcode;
        {
            boost::nowide::ifstream ifs(gcode_path.c_str(), std::ios::binary);
            if (!ifs) { BOOST_LOG_TRIVIAL(error) << "PING photo-tile: cannot open gcode " << gcode_path; return fail("cannot open gcode"); }
            std::stringstream ss;
            ss << ifs.rdbuf();
            gcode = ss.str();
        }
        std::string out;
        const int count = PingMix::build_photo_tile_gcode(gcode, palette, out);
        BOOST_LOG_TRIVIAL(info) << "PING photo-tile: printer_model='" << printer_model
                                << "' parts=" << palette.size() << " replaced=" << count;
        if (count <= 0)
            return ApplyStatus::NothingToDo; // 已處理過（重匯出）或 gcode 無 T（不應發生）→ 不重寫
        boost::nowide::ofstream ofs(gcode_path.c_str(), std::ios::binary | std::ios::trunc);
        if (!ofs) { BOOST_LOG_TRIVIAL(error) << "PING photo-tile: cannot write gcode " << gcode_path; return fail("cannot write gcode"); }
        ofs << out;
        ofs.close();
        return ofs.fail() ? fail("write gcode failed") : ApplyStatus::Replaced;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "PING photo-tile: failed: " << e.what();
        return fail(e.what());
    }
}

ApplyStatus apply_photo_tile(const std::string& gcode_path, const DynamicPrintConfig& config,
                             const std::map<int, std::string>& palette, std::string* why)
{
    return apply_photo_tile_impl(gcode_path, config, palette, why, true);
}

// 視窗版的工作室會先把尺寸收進「頂端搆得到」的範圍；命令列吃的是現成 3MF，這裡自己擋（塔由 PingCycleTower 擋）。
static bool tile_top_reachable(const Print& print, std::string& why)
{
    const PingDeltaReach::Geometry* geo = PingDeltaReach::find(print.config().printer_model.value);
    if (geo == nullptr)
        return true;
    BoundingBoxf bed;
    for (const Vec2d& p : print.config().printable_area.values) bed.merge(p);
    const Vec2d mid = (bed.defined ? bed.center() : Vec2d::Zero()) + Vec2d(print.get_plate_origin().x(), print.get_plate_origin().y());
    for (const PrintObject* obj : print.objects()) {
        if (obj->layers().empty())
            continue;
        const double reach = PingDeltaReach::reach_at(*geo, obj->layers().back()->print_z);
        for (const PrintInstance& inst : obj->instances()) {
            BoundingBox b = obj->bounding_box();
            b.translate(inst.shift);
            const double x = std::max(std::abs(unscale<double>(b.min.x()) - mid.x()), std::abs(unscale<double>(b.max.x()) - mid.x()));
            const double y = std::max(std::abs(unscale<double>(b.min.y()) - mid.y()), std::abs(unscale<double>(b.max.y()) - mid.y()));
            if (std::hypot(x, y) > reach + 1e-6) {
                why = "the tile is out of the nozzle's reach at its top; make it lower or narrower";
                return false;
            }
        }
    }
    return true;
}

// 換完之後整檔不得再有單獨的 T<n>（配方表沒有的工具號 build_photo_tile_gcode 會原樣留著）。
static bool has_leftover_tool_change(const std::string& gcode_path)
{
    boost::nowide::ifstream ifs(gcode_path.c_str(), std::ios::binary);
    if (!ifs)
        return true;
    for (std::string line; std::getline(ifs, line);) {
        const size_t a = line.find_first_not_of(" \t");
        if (a != std::string::npos && line[a] == 'T' && a + 1 < line.size() && std::isdigit(static_cast<unsigned char>(line[a + 1])))
            return true;
    }
    return false;
}

bool finish_cli_gcode(const Print& print, const std::string& gcode_path, std::string& why)
{
    why.clear();
    std::map<int, std::string> palette;
    const auto status = collect_palette(print, palette);
    if (status == PingMix::PhotoPaletteStatus::Invalid) {
        why = "photo-tile material assignments are incomplete";
        return false;
    }
    if (status == PingMix::PhotoPaletteStatus::Valid) {
        if (!tile_top_reachable(print, why))
            return false;
        // 剛切完的新檔一定有 T 可換 ⇒ 這裡 NothingToDo 也算失敗（GUI 端重匯出才會合法地遇到 0）。
        const ApplyStatus applied = apply_photo_tile_impl(gcode_path, print.full_print_config(), palette, &why, false);
        if (applied != ApplyStatus::Replaced) {
            if (why.empty())
                why = "no tool changes were converted to mixing commands";
            return false;
        }
        if (has_leftover_tool_change(gcode_path)) {
            why = "some tool changes have no mixing recipe";
            return false;
        }
    }
    if (!defer_in_retract_state_file(gcode_path)) {
        why = "retraction post-processing failed";
        return false;
    }
    return true;
}

} // namespace PingPhotoPost
} // namespace Slic3r
