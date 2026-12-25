// The Parameter Editor against nodes with real parameter services: nodes that are
// slow, that have no parameters, and widgets that are dragged or typed into.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "ui/param_editor_panel.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme.hpp"
#endif

using namespace std::chrono_literals;
using spectra::adapters::ros2::ParamEditorPanel;
using spectra::adapters::ros2::ParamType;
using spectra::adapters::ros2::ParamValue;

namespace
{

bool wait_for(const std::function<bool()>& done, std::chrono::milliseconds limit = 8s)
{
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end)
    {
        if (done())
            return true;
        std::this_thread::sleep_for(5ms);
    }
    return done();
}

ParamValue make_bool(bool v)
{
    ParamValue p;
    p.type     = ParamType::Bool;
    p.bool_val = v;
    return p;
}
ParamValue make_int(int64_t v)
{
    ParamValue p;
    p.type    = ParamType::Integer;
    p.int_val = v;
    return p;
}
ParamValue make_double(double v)
{
    ParamValue p;
    p.type       = ParamType::Double;
    p.double_val = v;
    return p;
}
ParamValue make_string(std::string v)
{
    ParamValue p;
    p.type       = ParamType::String;
    p.string_val = std::move(v);
    return p;
}

class Spinner
{
   public:
    explicit Spinner(const rclcpp::Node::SharedPtr& node)
    {
        executor_.add_node(node);
        thread_ = std::thread([this] { executor_.spin(); });
    }
    ~Spinner()
    {
        // cancel() before spin() has started is lost.
        while (!executor_.is_spinning())
            std::this_thread::sleep_for(1ms);
        executor_.cancel();
        thread_.join();
    }

   private:
    rclcpp::executors::SingleThreadedExecutor executor_;
    std::thread                               thread_;
};

// A node whose parameter services are written by hand, so that they can be slow
// and can report no parameter at all.
class FakeNode
{
   public:
    FakeNode(const std::string& name, std::map<std::string, ParamValue> values)
        : values_(std::move(values)),
          node_(std::make_shared<rclcpp::Node>(
              name,
              rclcpp::NodeOptions().start_parameter_services(false).start_parameter_event_publisher(
                  false)))
    {
        using namespace rcl_interfaces::srv;
        list_ = node_->create_service<ListParameters>(
            "~/list_parameters",
            [this](ListParameters::Request::SharedPtr, ListParameters::Response::SharedPtr res)
            {
                ++list_calls;
                std::this_thread::sleep_for(std::chrono::milliseconds(list_delay_ms.load()));
                std::lock_guard<std::mutex> lock(mutex_);
                for (const auto& [name, value] : values_)
                    res->result.names.push_back(name);
            });
        describe_ = node_->create_service<DescribeParameters>(
            "~/describe_parameters",
            [this](DescribeParameters::Request::SharedPtr  req,
                   DescribeParameters::Response::SharedPtr res)
            {
                std::lock_guard<std::mutex> lock(mutex_);
                for (const auto& name : req->names)
                    res->descriptors.push_back(descriptors_[name]);
            });
        get_ = node_->create_service<GetParameters>(
            "~/get_parameters",
            [this](GetParameters::Request::SharedPtr req, GetParameters::Response::SharedPtr res)
            {
                std::lock_guard<std::mutex> lock(mutex_);
                for (const auto& name : req->names)
                    res->values.push_back(values_[name].to_msg());
            });
        set_ = node_->create_service<SetParameters>(
            "~/set_parameters",
            [this](SetParameters::Request::SharedPtr req, SetParameters::Response::SharedPtr res)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(set_delay_ms.load()));
                std::lock_guard<std::mutex> lock(mutex_);
                for (const auto& p : req->parameters)
                {
                    const ParamValue value = ParamValue::from_msg(p.value);
                    values_[p.name]        = value;
                    writes_.emplace_back(p.name, value);
                    rcl_interfaces::msg::SetParametersResult ok;
                    ok.successful = true;
                    res->results.push_back(ok);
                }
            });
        spinner_ = std::make_unique<Spinner>(node_);
    }

    std::string name() const { return node_->get_fully_qualified_name(); }
    void        set_range(const std::string& param, double from, double to, double step = 0.0)
    {
        rcl_interfaces::msg::FloatingPointRange range;
        range.from_value = from;
        range.to_value   = to;
        range.step       = step;
        std::lock_guard<std::mutex> lock(mutex_);
        descriptors_[param].floating_point_range = {range};
    }
    void set_int_range(const std::string& param, int64_t from, int64_t to, uint64_t step = 0)
    {
        rcl_interfaces::msg::IntegerRange range;
        range.from_value = from;
        range.to_value   = to;
        range.step       = step;
        std::lock_guard<std::mutex> lock(mutex_);
        descriptors_[param].integer_range = {range};
    }
    std::vector<std::pair<std::string, ParamValue>> writes() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return writes_;
    }

    std::atomic<int> list_delay_ms{0};
    std::atomic<int> set_delay_ms{0};
    std::atomic<int> list_calls{0};

   private:
    mutable std::mutex                                              mutex_;
    std::map<std::string, ParamValue>                               values_;
    std::map<std::string, rcl_interfaces::msg::ParameterDescriptor> descriptors_;
    std::vector<std::pair<std::string, ParamValue>>                 writes_;
    rclcpp::Node::SharedPtr                                         node_;
    rclcpp::ServiceBase::SharedPtr                                  list_, describe_, get_, set_;
    std::unique_ptr<Spinner>                                        spinner_;
};

class ParamEditorServicesTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        node_    = std::make_shared<rclcpp::Node>("param_editor_client");
        spinner_ = std::make_unique<Spinner>(node_);
        panel_   = std::make_unique<ParamEditorPanel>(node_);
    }
    void TearDown() override
    {
        panel_.reset();
        spinner_.reset();
        node_.reset();
    }

    bool load(const FakeNode& target)
    {
        panel_->set_target_node(target.name());
        panel_->refresh();
        return wait_for([&] { return panel_->is_loaded() && !panel_->is_refreshing(); });
    }

    rclcpp::Node::SharedPtr           node_;
    std::unique_ptr<Spinner>          spinner_;
    std::unique_ptr<ParamEditorPanel> panel_;
};

}   // namespace

TEST_F(ParamEditorServicesTest, ANodeWithoutParametersLoads)
{
    FakeNode empty("pe_empty", {});
    panel_->set_target_node(empty.name());
    panel_->refresh();
    if (!wait_for([&] { return !panel_->is_refreshing(); }))
    {
        // The worker hangs with the panel's lock held: the panel cannot be destroyed.
        (void)panel_.release();
        FAIL() << "the refresh never ended";
    }
    EXPECT_TRUE(panel_->is_loaded());
    EXPECT_TRUE(panel_->param_names().empty());
    EXPECT_EQ(panel_->last_error(), "");
}

TEST_F(ParamEditorServicesTest, TheAnswerOfTheNodeLeftBehindIsDropped)
{
    FakeNode slow("pe_slow", {{"only_in_slow", make_bool(true)}});
    FakeNode fast("pe_fast", {{"only_in_fast", make_bool(true)}});
    slow.list_delay_ms = 1000;

    panel_->set_target_node(slow.name());
    panel_->refresh();
    ASSERT_TRUE(wait_for([&] { return slow.list_calls.load() == 1; }));
    panel_->set_target_node(fast.name());
    panel_->refresh();

    EXPECT_TRUE(wait_for([&] { return panel_->param_names().size() == 1; }));
    EXPECT_EQ(panel_->param_names(), std::vector<std::string>{"only_in_fast"});
    std::this_thread::sleep_for(1200ms);   // the slow answer has arrived by now
    EXPECT_EQ(panel_->param_names(), std::vector<std::string>{"only_in_fast"});
    EXPECT_FALSE(panel_->is_refreshing());
}

TEST_F(ParamEditorServicesTest, APresetIsComparedWithTheNodeBeforeItIsWritten)
{
    FakeNode robot("pe_preset", {{"gain", make_double(2.0)}, {"name", make_string("a")}});
    FakeNode other("pe_preset_other", {{"gain", make_double(5.0)}, {"flag", make_bool(true)}});
    const std::string file =
        (std::filesystem::temp_directory_path() / "spectra_param_preset.yaml").string();
    ASSERT_TRUE(load(robot));
    EXPECT_FALSE(panel_->save_preset("bad", "/no/such/folder/p.yaml"));
    EXPECT_NE(panel_->last_error().find("/no/such/folder/p.yaml"), std::string::npos);
    ASSERT_TRUE(panel_->save_preset("p", file));

    ASSERT_TRUE(load(other));
    spectra::adapters::ros2::PresetPlan plan;
    std::string                         error;
    ASSERT_TRUE(panel_->plan_preset(file, plan, error)) << error;
    EXPECT_EQ(plan.node_name, other.name());
    EXPECT_EQ(plan.source_node, robot.name());
    ASSERT_EQ(plan.values.size(), 1u);
    EXPECT_EQ(plan.values[0].first, "gain");
    ASSERT_EQ(plan.skipped.size(), 1u);   // "name" is no parameter of this node
    EXPECT_TRUE(other.writes().empty());

    panel_->apply_preset(plan);
    ASSERT_TRUE(wait_for([&] { return other.writes().size() == 1; }));
    EXPECT_EQ(other.writes()[0].second.type, ParamType::Double);
    EXPECT_DOUBLE_EQ(other.writes()[0].second.double_val, 2.0);
    EXPECT_TRUE(robot.writes().empty());
    std::filesystem::remove(file);
}

// Every edit can be taken back, the last one first; Apply and a preset as a whole.
TEST_F(ParamEditorServicesTest, UndoGoesBackThroughAllEdits)
{
    FakeNode robot("pe_undo", {{"a", make_int(1)}, {"b", make_int(2)}, {"c", make_int(3)}});
    FakeNode other("pe_undo_other", {{"a", make_int(1)}});
    ASSERT_TRUE(load(robot));
    const auto value = [&](const char* name) { return panel_->param_entry(name).current.int_val; };

    panel_->set_live_edit(true);
    panel_->edit_param("a", make_int(10), true);
    ASSERT_TRUE(wait_for([&] { return value("a") == 10; }));
    panel_->edit_param("b", make_int(20), true);
    ASSERT_TRUE(wait_for([&] { return value("b") == 20; }));

    panel_->set_live_edit(false);
    for (const char* name : {"a", "b", "c"})
        panel_->edit_param(name, make_int(100), true);
    ASSERT_TRUE(panel_->apply_staged());
    ASSERT_TRUE(wait_for([&] { return panel_->staged_count() == 0; }));
    EXPECT_EQ(robot.writes().size(), 5u);
    EXPECT_EQ(panel_->undo_description(), "a: 100 -> 10\nb: 100 -> 20\nc: 100 -> 3");

    // Another node has its own list, and the one of this node waits for it.
    ASSERT_TRUE(load(other));
    EXPECT_FALSE(panel_->can_undo());
    EXPECT_FALSE(panel_->undo_last());
    ASSERT_TRUE(load(robot));

    ASSERT_TRUE(panel_->undo_last());
    ASSERT_TRUE(wait_for([&] { return value("a") == 10 && value("b") == 20 && value("c") == 3; }));
    ASSERT_TRUE(panel_->undo_last());
    ASSERT_TRUE(wait_for([&] { return value("b") == 2; }));
    EXPECT_EQ(value("a"), 10);
    ASSERT_TRUE(panel_->undo_last());
    ASSERT_TRUE(wait_for([&] { return value("a") == 1; }));
    EXPECT_FALSE(panel_->can_undo());
    EXPECT_TRUE(other.writes().empty());
}

#ifdef SPECTRA_USE_IMGUI

namespace
{

class ParamEditorWidgetTest : public ParamEditorServicesTest
{
   protected:
    void SetUp() override
    {
        ParamEditorServicesTest::SetUp();
        panel_->set_live_edit(true);
        spectra::ui::ThemeManager::set_current(&theme_);
        ImGui::CreateContext();
        ImGuiIO& io                     = ImGui::GetIO();
        io.DisplaySize                  = ImVec2(1000.0f, 800.0f);
        io.DeltaTime                    = 1.0f / 60.0f;
        io.IniFilename                  = nullptr;
        io.ConfigWindowsResizeFromEdges = false;
        (void)spectra::ui::theme();   // the first use sets ImGui's sizes
        io.Fonts->AddFontDefault();
        unsigned char* px = nullptr;
        int            w = 0, h = 0;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    }
    void TearDown() override
    {
        ImGui::DestroyContext();
        spectra::ui::ThemeManager::set_current(nullptr);
        ParamEditorServicesTest::TearDown();
    }

    void frame(int n = 1)
    {
        for (int i = 0; i < n; ++i)
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
            ImGui::SetNextWindowSize(ImVec2(1000.0f, 700.0f));
            panel_->draw(nullptr);
            any_hovered_ = ImGui::IsAnyItemHovered();
            ImGui::Render();
        }
    }
    void mouse(float x, float y)
    {
        ImGui::GetIO().AddMousePosEvent(x, y);
        frame();
    }
    void button(bool down)
    {
        ImGui::GetIO().AddMouseButtonEvent(0, down);
        frame();
    }
    void key(ImGuiKey k)
    {
        ImGui::GetIO().AddKeyEvent(k, true);
        frame();
        ImGui::GetIO().AddKeyEvent(k, false);
        frame();
    }
    // Put the mouse on the value widget of the only row, below the tool bar.
    ImVec2 to_widget()
    {
        mouse(500.0f, 750.0f);
        frame(4);   // the window and the table find their sizes; nothing is hovered any more
        const float x = 460.0f;
        for (float y = 600.0f; y > 40.0f; y -= 4.0f)
        {
            mouse(x, y);
            if (any_hovered_)
            {
                mouse(x, y - 6.0f);
                EXPECT_TRUE(any_hovered_);
                return ImVec2(x, y - 6.0f);
            }
        }
        ADD_FAILURE() << "no widget found";
        return ImVec2(0.0f, 0.0f);
    }

    spectra::ui::ThemeManager theme_;
    bool                      any_hovered_ = false;
};

}   // namespace

TEST_F(ParamEditorWidgetTest, ADragWritesTheValueOnceAndUndoRestoresIt)
{
    FakeNode robot("pe_drag", {{"gain", make_double(1.0)}});
    robot.set_range("gain", 0.0, 5.0);
    ASSERT_TRUE(load(robot));

    const ImVec2 at = to_widget();
    button(true);
    for (int i = 1; i <= 20; ++i)
    {
        mouse(at.x + 5.0f * static_cast<float>(i), at.y);
        std::this_thread::sleep_for(10ms);   // time for a write per step
    }
    EXPECT_TRUE(robot.writes().empty()) << "written while the mouse was still down";
    button(false);
    ASSERT_TRUE(wait_for([&] { return panel_->can_undo() && panel_->staged_count() == 0; }));
    std::this_thread::sleep_for(200ms);
    ASSERT_EQ(robot.writes().size(), 1u);
    EXPECT_GT(robot.writes()[0].second.double_val, 1.0);

    ASSERT_TRUE(panel_->undo_last());
    ASSERT_TRUE(wait_for([&] { return robot.writes().size() == 2; }));
    EXPECT_DOUBLE_EQ(robot.writes().back().second.double_val, 1.0);
}

// A press that slips, as when text is selected, is no edit of a robot.
TEST_F(ParamEditorWidgetTest, TheMouseDoesNotDragANumberWithoutARange)
{
    for (const auto& value : {make_double(1.5), make_int(3)})
    {
        FakeNode robot("pe_slip", {{"value", value}});
        ASSERT_TRUE(load(robot));
        const ImVec2 at = to_widget();
        button(true);
        for (int i = 1; i <= 7; ++i)
            mouse(at.x + 10.0f * static_cast<float>(i), at.y);
        button(false);
        mouse(500.0f, 650.0f);
        button(true);
        button(false);
        EXPECT_EQ(panel_->param_entry("value").staged, value);
        std::this_thread::sleep_for(200ms);
        EXPECT_TRUE(robot.writes().empty());
    }
}

TEST_F(ParamEditorWidgetTest, ANumberIsTyped)
{
    FakeNode robot("pe_type", {{"gain", make_double(1.0 / 3.0)}});
    ASSERT_TRUE(load(robot));
    // Escape brings the text back, and with it the value and not only what is shown of it.
    to_widget();
    button(true);
    button(false);
    ImGui::GetIO().AddInputCharacter('7');
    frame(2);
    EXPECT_DOUBLE_EQ(panel_->param_entry("gain").staged.double_val, 7.0);
    key(ImGuiKey_Escape);
    EXPECT_DOUBLE_EQ(panel_->param_entry("gain").staged.double_val, 1.0 / 3.0);
    std::this_thread::sleep_for(200ms);
    EXPECT_TRUE(robot.writes().empty());

    to_widget();
    button(true);
    button(false);
    ImGui::GetIO().AddInputCharactersUTF8("2.25");
    frame(2);
    key(ImGuiKey_Enter);
    ASSERT_TRUE(wait_for([&] { return !robot.writes().empty(); }));
    EXPECT_DOUBLE_EQ(robot.writes()[0].second.double_val, 2.25);
}

// A node refuses values between the steps of a range.
TEST_F(ParamEditorWidgetTest, ASliderGivesValuesTheNodeTakes)
{
    panel_->set_live_edit(false);
    FakeNode robot("pe_steps", {{"value", make_double(0.5)}});
    robot.set_range("value", 0.5, 2.0, 0.4);
    ASSERT_TRUE(load(robot));
    const auto staged_at = [this](float x)
    {
        const ImVec2 at = to_widget();
        button(true);
        mouse(x, at.y);
        button(false);
        return panel_->param_entry("value").staged;
    };
    EXPECT_DOUBLE_EQ(staged_at(900.0f).double_val, 2.0);   // the end is always allowed
    EXPECT_DOUBLE_EQ(staged_at(100.0f).double_val, 0.5);
    const double middle = staged_at(470.0f).double_val;
    EXPECT_TRUE(middle == 0.9 || middle == 1.3 || middle == 1.7) << middle;

    FakeNode whole("pe_int_steps", {{"value", make_int(10)}});
    whole.set_int_range("value", 10, 30, 8);
    ASSERT_TRUE(load(whole));
    EXPECT_EQ(staged_at(900.0f).int_val, 30);
    EXPECT_EQ(staged_at(100.0f).int_val, 10);
    const int64_t between = staged_at(470.0f).int_val;
    EXPECT_TRUE(between == 18 || between == 26) << between;

    // Dear ImGui has no sliders this long.
    FakeNode endless("pe_endless", {{"value", make_int(5)}});
    endless.set_int_range("value", 0, INT64_MAX);
    ASSERT_TRUE(load(endless));
    EXPECT_EQ(staged_at(900.0f).int_val, 5);
    EXPECT_TRUE(robot.writes().empty());
    EXPECT_TRUE(whole.writes().empty());
}

TEST_F(ParamEditorWidgetTest, ALongTextIsNotCut)
{
    const std::string text(1000, 'a');
    FakeNode          robot("pe_text", {{"path", make_string(text)}});
    ASSERT_TRUE(load(robot));

    to_widget();
    button(true);
    button(false);
    key(ImGuiKey_End);
    ImGui::GetIO().AddInputCharacter('x');
    frame(2);
    key(ImGuiKey_Enter);
    ASSERT_TRUE(wait_for([&] { return !robot.writes().empty(); }));
    EXPECT_EQ(robot.writes()[0].second.string_val, text + "x");
}

// Enter is not needed: a click elsewhere ends the edit and writes it, once.
TEST_F(ParamEditorWidgetTest, ATypedTextIsWrittenWhenTheFieldLosesTheFocus)
{
    FakeNode robot("pe_focus", {{"path", make_string("ab")}});
    ASSERT_TRUE(load(robot));

    to_widget();
    button(true);
    button(false);
    key(ImGuiKey_End);
    ImGui::GetIO().AddInputCharacter('x');
    frame(2);
    ImGui::GetIO().AddInputCharacter('y');
    frame(2);
    EXPECT_TRUE(robot.writes().empty());
    mouse(500.0f, 650.0f);
    button(true);
    button(false);
    ASSERT_TRUE(wait_for([&] { return !robot.writes().empty(); }));
    std::this_thread::sleep_for(100ms);
    ASSERT_EQ(robot.writes().size(), 1u);
    EXPECT_EQ(robot.writes()[0].second.string_val, "abxy");
}

TEST_F(ParamEditorWidgetTest, AnArrayIsEditedAsText)
{
    ParamValue list;
    list.type      = ParamType::IntegerArray;
    list.int_array = {1, 2};
    FakeNode robot("pe_array", {{"ids", list}});
    ASSERT_TRUE(load(robot));

    const auto type_at_end = [this](const char* text)
    {
        to_widget();
        button(true);
        button(false);
        key(ImGuiKey_End);
        key(ImGuiKey_Backspace);
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frame(2);
        key(ImGuiKey_Enter);
    };
    type_at_end(", x]");   // not a list of integers: nothing is written, the text stays
    std::this_thread::sleep_for(200ms);
    EXPECT_TRUE(robot.writes().empty());
    key(ImGuiKey_Escape);
    to_widget();
    button(true);
    button(false);
    key(ImGuiKey_End);
    key(ImGuiKey_Backspace);
    key(ImGuiKey_Backspace);
    ImGui::GetIO().AddInputCharactersUTF8("3]");
    frame(2);
    key(ImGuiKey_Enter);
    ASSERT_TRUE(wait_for([&] { return !robot.writes().empty(); }));
    EXPECT_EQ(robot.writes()[0].second.int_array, (std::vector<int64_t>{1, 2, 3}));
}

TEST_F(ParamEditorWidgetTest, AWriteGoesToTheNodeItWasMadeFor)
{
    FakeNode first("pe_first", {{"gain", make_double(1.0)}});
    FakeNode second("pe_second", {{"gain", make_double(1.0)}});
    first.set_range("gain", 0.0, 5.0);
    first.set_delay_ms = 400;
    ASSERT_TRUE(load(first));

    // Two edits: the second write waits for the slow answer to the first one.
    const ImVec2 at = to_widget();
    for (const float dx : {50.0f, -100.0f})
    {
        button(true);
        mouse(at.x + dx, at.y);
        button(false);
        mouse(at.x, at.y);
        frame(30);                            // or the second click is a double click
        std::this_thread::sleep_for(100ms);   // the first write is on its way
    }
    panel_->set_target_node(second.name());

    EXPECT_TRUE(wait_for([&] { return first.writes().size() == 2; }, 3s))
        << first.writes().size() << " writes; " << panel_->last_error();
    EXPECT_TRUE(second.writes().empty()) << "a write for the other node";
}

#endif

int main(int argc, char** argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    rclcpp::init(argc, argv);
    const int rc = RUN_ALL_TESTS();
    rclcpp::shutdown();
    return rc;
}
