#include <catch2/catch_all.hpp>

#include "libslic3r/GCode/PingPhotoTilePost.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <sstream>

// 照片磚切完檔的收尾（GUI 與命令列共用，牌 c-1223-PTCLI-01）。
// 重點不是「會不會換」，是「不能換的時候，檔案一個位元組都不能動、而且要說得出原因」。

using namespace Slic3r;
using PingPhotoPost::ApplyStatus;

namespace {

struct TempGcode
{
    boost::filesystem::path path = boost::filesystem::temp_directory_path() /
                                   boost::filesystem::unique_path("ping-tile-%%%%-%%%%.gcode");
    explicit TempGcode(const std::string& text) { write(text); }
    ~TempGcode() { boost::system::error_code ec; boost::filesystem::remove(path, ec); }
    void write(const std::string& text)
    {
        boost::nowide::ofstream f(path.string(), std::ios::binary | std::ios::trunc);
        f << text;
    }
    std::string read() const
    {
        boost::nowide::ifstream f(path.string(), std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        return ss.str();
    }
};

DynamicPrintConfig machine(const std::string& model, double nozzle, size_t filaments)
{
    DynamicPrintConfig c;
    c.set_key_value("printer_model", new ConfigOptionString(model));
    c.set_key_value("nozzle_diameter", new ConfigOptionFloats({nozzle}));
    c.set_key_value("filament_diameter", new ConfigOptionFloats(std::vector<double>(filaments, 1.75)));
    return c;
}

const std::string TWO_TOOLS = "G1 X1 Y1 E1\nT0\nG1 X2 Y2 E1\nT1\nG1 X3 Y3 E1\n";
const std::map<int, std::string> DUAL = {{0, "M6051 S0"}, {1, "M6051 S1"}};

bool has_bare_tool(const std::string& gcode)
{
    std::istringstream in(gcode);
    for (std::string line; std::getline(in, line);)
        if (line.size() >= 2 && line[0] == 'T' && std::isdigit(static_cast<unsigned char>(line[1])))
            return true;
    return false;
}

} // namespace

TEST_CASE("Photo-tile post step replaces every tool change", "[PingColorMix][PhotoTile]")
{
    TempGcode  g(TWO_TOOLS);
    const auto cfg = machine("FD300 同進照片磚", 0.4, 2);

    REQUIRE(PingPhotoPost::apply_photo_tile(g.path.string(), cfg, DUAL) == ApplyStatus::Replaced);
    const std::string once = g.read();
    REQUIRE_FALSE(has_bare_tool(once));
    REQUIRE(once.find("M6051 S0") != std::string::npos);
    REQUIRE(once.find("M6051 S1") != std::string::npos);

    // 重匯出：第二次沒有東西可換，檔案不變。
    REQUIRE(PingPhotoPost::apply_photo_tile(g.path.string(), cfg, DUAL) == ApplyStatus::NothingToDo);
    REQUIRE(g.read() == once);
}

TEST_CASE("Photo-tile post step refuses without touching the file", "[PingColorMix][PhotoTile]")
{
    TempGcode   g(TWO_TOOLS);
    std::string why;
    auto refused = [&](const DynamicPrintConfig& cfg, const std::map<int, std::string>& palette) {
        why.clear();
        const auto status = PingPhotoPost::apply_photo_tile(g.path.string(), cfg, palette, &why);
        return status == ApplyStatus::Refused && !why.empty() && g.read() == TWO_TOOLS;
    };

    SECTION("not a mixing machine")      { REQUIRE(refused(machine("FD300", 0.4, 2), DUAL)); }
    SECTION("classic machine")           { REQUIRE(refused(machine("DUAL 300 同進", 0.4, 2), DUAL)); }
    SECTION("two-way recipe on FF")      { REQUIRE(refused(machine("FF800 同進照片磚", 0.4, 2), DUAL)); }
    SECTION("four-way recipe on FD")     { REQUIRE(refused(machine("FD300 同進照片磚", 0.4, 2),
                                                           {{0, "M6052 A100 B0 C0 D0"}, {1, "M6052 A0 B100 C0 D0"}})); }
    SECTION("fewer filaments than parts") { REQUIRE(refused(machine("FD300 同進照片磚", 0.4, 1), DUAL)); }
    SECTION("empty palette")             { REQUIRE(refused(machine("FD300 同進照片磚", 0.4, 2), {})); }
}

TEST_CASE("Photo-tile post step reports an unreadable file", "[PingColorMix][PhotoTile]")
{
    std::string why;
    const auto  missing = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("ping-none-%%%%.gcode");
    REQUIRE(PingPhotoPost::apply_photo_tile(missing.string(), machine("FD300 同進照片磚", 0.4, 2), DUAL, &why) == ApplyStatus::Failed);
    REQUIRE_FALSE(why.empty());
    REQUIRE_FALSE(PingPhotoPost::defer_in_retract_state_file(missing.string()));
}

TEST_CASE("Photo-tile capability needs marker, family and a legal nozzle", "[PingColorMix][PhotoTile]")
{
    REQUIRE(photo_tile_capability_of_config(machine("FD300 同進照片磚", 0.4, 2)).is_photo_tile);
    REQUIRE(photo_tile_capability_of_config(machine("FF800 同進照片磚", 1.0, 4)).mode == "quad");
    REQUIRE_FALSE(photo_tile_capability_of_config(machine("FD300 同進", 0.4, 2)).is_photo_tile);

    const auto bad = photo_tile_capability_of_config(machine("FD300 同進照片磚", 0.8, 2));
    REQUIRE_FALSE(bad.is_photo_tile);
    REQUIRE(bad.has_photo_tile_marker);
    REQUIRE_FALSE(bad.reject_reason.empty());
}
