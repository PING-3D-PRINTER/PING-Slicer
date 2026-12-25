#ifndef slic3r_GCode_PingPhotoTilePost_hpp_
#define slic3r_GCode_PingPhotoTilePost_hpp_

// =====================================================================
// PING 照片磚：切片完成後對 G-code 檔做的收尾（2026-12-23，牌 c-1223-PTCLI-01）
//
// 為什麼搬到 libslic3r：這段原本是 GUI 的 BackgroundSlicingProcess 私有函式，命令列切片
// （ping-slicer --slice）沒有跑 ⇒ 命令列切出來的照片磚留著整檔的 `T<n>`，直接印會錯。
// 現在 GUI 與命令列呼叫同一支。規則正本仍是 PingColorMix（純字串處理）與 PingCycleTower（名冊）。
// =====================================================================

#include <map>
#include <string>

#include "PingColorMix.hpp"

namespace Slic3r {

class DynamicPrintConfig;
class Print;

struct PhotoTileCapability
{
    bool        is_photo_tile = false;   // 這台機是不是照片磚機（marker＋家族＋口徑全合法）
    /* 只看機型名有沒有「同進照片磚」，不管家族／口徑合不合法。
       誰該用它：**排除性**的判斷（例如混色 UI 要不要藏——Eric 2026-08-22 令照片磚機不給混色）。
       為什麼不能用 is_photo_tile：那是「這台機能不能拿來產照片磚」的能力判定，口徑不合法時是 false；
       但一台名字叫「同進照片磚」、口徑被改壞的機器，依然不該冒出混色曲線 UI ⇒ 排除要看 marker。 */
    bool        has_photo_tile_marker = false;
    bool        is_mixing     = false;   // 同進混色機（照片磚機是它的子集）
    bool        is_classic    = false;   // Classic 前代（DUAL 開頭、Marlin）＝照片磚不支援
    std::string mode;                    // "dual"｜"quad"（非同進機＝空）
    double      nozzle_mm  = 0.0;        // effective nozzle（讀 nozzle_diameter[0]）
    std::string preset_name;             // 判定所依據的 preset 名（診斷用）
    std::string printer_model;           // 判定所依據的 printer_model（診斷用）
    std::string family;                  // "FD"／"FF"（診斷用）
    std::string reject_reason;           // 有 marker 卻不算照片磚機時的原因（診斷用）
};

// 單一判定（純函式）：任一組設定。後處理閘門走這支，不要自己比字串。
PhotoTileCapability photo_tile_capability_of_config(const DynamicPrintConfig& config,
                                                    const std::string& preset_name = std::string());

namespace PingPhotoPost {

enum class ApplyStatus {
    Replaced,      // 有替換、檔已重寫
    NothingToDo,   // 沒有可替換的 T（重匯出＝已處理過）
    Refused,       // 機型／配方／線材數對不上，G-code 未動
    Failed         // 讀寫檔失敗
};

// 蒐集照片磚名冊與每支工具的混色配方。
PingMix::PhotoPaletteStatus collect_palette(const Print& print, std::map<int, std::string>& palette);

// 把 `T<n>` 換成該零件的 M6051／M6052。why（可為 nullptr）＝沒替換的原因（英文，記錄用）。
ApplyStatus apply_photo_tile(const std::string& gcode_path, const DynamicPrintConfig& config,
                             const std::map<int, std::string>& palette, std::string* why = nullptr);

// 回抽態裡的 SET_RETRACTION／M6051／M6052 延到 G11 之後。失敗回 false。
bool defer_in_retract_state_file(const std::string& gcode_path);

// 命令列切片用的整套收尾：不是照片磚＝只做回抽態延後；是照片磚＝一定要全部轉成混色指令，
// 做不到就回 false 並在 why 說明（呼叫端必須當成切片失敗，不得交出這份 G-code）。
bool finish_cli_gcode(const Print& print, const std::string& gcode_path, std::string& why);

} // namespace PingPhotoPost
} // namespace Slic3r

#endif // slic3r_GCode_PingPhotoTilePost_hpp_
