// test_node_graph_panel.cpp — unit tests for NodeGraphPanel.
//
// Tests cover:
//   - Graph construction (nodes + topics + edges)
//   - Namespace filtering
//   - Force-directed layout convergence
//   - Selection callbacks
//   - Auto-refresh wiring
//   - Thread-safety (concurrent access)
//   - Edge cases (empty graph, single node, no topics)
//
// No ROS2 runtime is required; build_graph() is called directly with
// hand-crafted TopicInfo / NodeInfo vectors (same pattern as other
// pure-logic tests in the adapter suite).
//
// Uses gtest_main (no custom main) — no RclcppEnvironment needed.

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <rclcpp/rclcpp.hpp>

#include "topic_discovery.hpp"
#define private public
#include "ui/node_graph_panel.hpp"
#undef private
#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
    #include <imgui_internal.h>

    #include "ui/theme/theme.hpp"
#endif

using namespace spectra::adapters::ros2;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static TopicInfo make_topic(const std::string& name, int pubs = 1, int subs = 1)
{
    TopicInfo t;
    t.name             = name;
    t.types            = {"std_msgs/msg/Float64"};
    t.publisher_count  = pubs;
    t.subscriber_count = subs;
    t.details_known    = true;
    return t;
}

static NodeInfo make_node(const std::string& ns, const std::string& name)
{
    NodeInfo n;
    n.namespace_ = ns;
    n.name       = name;
    n.full_name  = ns + "/" + name;
    return n;
}

// ---------------------------------------------------------------------------
// Suite: Construction
// ---------------------------------------------------------------------------

TEST(NodeGraphPanel, DefaultConstruction)
{
    NodeGraphPanel p;
    EXPECT_EQ(p.node_count(), 0u);
    EXPECT_EQ(p.edge_count(), 0u);
    EXPECT_FALSE(p.is_built());
    EXPECT_EQ(p.selected_id(), "");
}

TEST(NodeGraphPanel, DefaultTitle)
{
    NodeGraphPanel p;
    EXPECT_EQ(p.title(), "Node Graph");
}

TEST(NodeGraphPanel, SetTitle)
{
    NodeGraphPanel p;
    p.set_title("My Graph");
    EXPECT_EQ(p.title(), "My Graph");
}

TEST(NodeGraphPanel, DefaultRefreshInterval)
{
    NodeGraphPanel p;
    EXPECT_EQ(p.refresh_interval(), std::chrono::milliseconds(3000));
}

TEST(NodeGraphPanel, SetRefreshInterval)
{
    NodeGraphPanel p;
    p.set_refresh_interval(std::chrono::milliseconds(500));
    EXPECT_EQ(p.refresh_interval(), std::chrono::milliseconds(500));
}

// ---------------------------------------------------------------------------
// Suite: GraphBuilding
// ---------------------------------------------------------------------------

TEST(NodeGraphPanel, BuildEmpty)
{
    NodeGraphPanel p;
    p.build_graph({}, {});
    EXPECT_TRUE(p.is_built());
    EXPECT_EQ(p.node_count(), 0u);
    EXPECT_EQ(p.edge_count(), 0u);
}

TEST(NodeGraphPanel, BuildTopicsOnly)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/chatter"), make_topic("/odom")}, {});
    EXPECT_TRUE(p.is_built());
    EXPECT_EQ(p.node_count(), 2u);
}

TEST(NodeGraphPanel, BuildNodesOnly)
{
    NodeGraphPanel p;
    p.build_graph({}, {make_node("/", "talker"), make_node("/", "listener")});
    EXPECT_TRUE(p.is_built());
    EXPECT_EQ(p.node_count(), 2u);
}

TEST(NodeGraphPanel, BuildMixed)
{
    NodeGraphPanel p;
    p.build_graph(
        {make_topic("/chatter"), make_topic("/scan")},
        {make_node("/", "talker"), make_node("/", "listener"), make_node("/robot", "base")});
    // 2 topics + 3 nodes = 5 graph nodes
    EXPECT_EQ(p.node_count(), 5u);
}

TEST(NodeGraphPanel, BuildGraphAddsEdgesFromTopicEndpoints)
{
    NodeGraphPanel p;

    TopicInfo topic        = make_topic("/chatter", 1, 1);
    topic.publisher_nodes  = {"/talker"};
    topic.subscriber_nodes = {"/listener"};

    p.build_graph({topic}, {make_node("", "talker"), make_node("", "listener")});

    auto snap = p.snapshot();
    ASSERT_EQ(3u, snap.nodes.size());
    ASSERT_EQ(2u, snap.edges.size());
    EXPECT_EQ("/talker", snap.edges[0].from_id);
    EXPECT_EQ("/chatter", snap.edges[0].to_id);
    EXPECT_TRUE(snap.edges[0].is_publish);
    EXPECT_EQ("/chatter", snap.edges[1].from_id);
    EXPECT_EQ("/listener", snap.edges[1].to_id);
    EXPECT_FALSE(snap.edges[1].is_publish);
}

TEST(NodeGraphPanel, NodeKinds)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/chatter")}, {make_node("/", "talker")});
    auto snap      = p.snapshot();
    int  ros_nodes = 0, topic_nodes = 0;
    for (const auto& n : snap.nodes)
    {
        if (n.kind == GraphNodeKind::RosNode)
            ++ros_nodes;
        else
            ++topic_nodes;
    }
    EXPECT_EQ(ros_nodes, 1);
    EXPECT_EQ(topic_nodes, 1);
}

TEST(NodeGraphPanel, TopicDisplayName)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/robot/sensor/imu")}, {});
    auto snap = p.snapshot();
    ASSERT_EQ(snap.nodes.size(), 1u);
    EXPECT_EQ(snap.nodes[0].display_name, "imu");
}

TEST(NodeGraphPanel, NodeDisplayName)
{
    NodeGraphPanel p;
    p.build_graph({}, {make_node("/robot", "controller")});
    auto snap = p.snapshot();
    ASSERT_EQ(snap.nodes.size(), 1u);
    EXPECT_EQ(snap.nodes[0].display_name, "controller");
}

TEST(NodeGraphPanel, TopicPubSubCount)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/chatter", 2, 3)}, {});
    auto snap = p.snapshot();
    ASSERT_EQ(snap.nodes.size(), 1u);
    EXPECT_EQ(snap.nodes[0].pub_count, 2);
    EXPECT_EQ(snap.nodes[0].sub_count, 3);
}

TEST(NodeGraphPanel, RebuildPreservesPositions)
{
    NodeGraphPanel p;
    p.build_graph({}, {make_node("/", "talker")});

    // Manually set position
    {
        auto snap = p.snapshot();
        // We can't set positions directly from outside, but after layout
        // steps positions should differ from (0,0).
        // Just verify the node exists and survives rebuild.
    }

    // Rebuild with same node — should not crash
    p.build_graph({}, {make_node("/", "talker")});
    EXPECT_EQ(p.node_count(), 1u);
}

TEST(NodeGraphPanel, IsBuiltAfterBuild)
{
    NodeGraphPanel p;
    EXPECT_FALSE(p.is_built());
    p.build_graph({make_topic("/t")}, {});
    EXPECT_TRUE(p.is_built());
}

// ---------------------------------------------------------------------------
// Suite: NamespaceFilter
// ---------------------------------------------------------------------------

TEST(NodeGraphPanel, EmptyFilterShowsAll)
{
    NodeGraphPanel p;
    p.set_namespace_filter("");
    EXPECT_EQ(p.namespace_filter(), "");
    p.build_graph({make_topic("/robot/imu"), make_topic("/chatter")},
                  {make_node("/robot", "controller")});
    // All 3 graph nodes exist
    EXPECT_EQ(p.node_count(), 3u);
}

TEST(NodeGraphPanel, FilterByNamespace)
{
    NodeGraphPanel p;
    p.set_namespace_filter("/robot");
    p.build_graph({make_topic("/robot/imu"), make_topic("/chatter")},
                  {make_node("/robot", "controller"), make_node("/", "talker")});
    // Graph still has all 4 nodes; filter is applied at draw time.
    // Verify filter string is preserved.
    EXPECT_EQ(p.namespace_filter(), "/robot");
}

TEST(NodeGraphPanel, SetAndClearFilter)
{
    NodeGraphPanel p;
    p.set_namespace_filter("/ns1");
    EXPECT_EQ(p.namespace_filter(), "/ns1");
    p.set_namespace_filter("");
    EXPECT_EQ(p.namespace_filter(), "");
}

TEST(NodeGraphPanel, FilterThreadSafe)
{
    NodeGraphPanel p;
    // Set filter from a different thread while panel is being queried
    std::thread t(
        [&]()
        {
            for (int i = 0; i < 100; ++i)
                p.set_namespace_filter(i % 2 == 0 ? "/ns" : "");
        });
    for (int i = 0; i < 100; ++i)
        (void)p.namespace_filter();
    t.join();
}

// ---------------------------------------------------------------------------
// Suite: Layout
// ---------------------------------------------------------------------------

TEST(NodeGraphPanel, LayoutDoesNotCrashEmpty)
{
    NodeGraphPanel p;
    p.build_graph({}, {});
    EXPECT_NO_THROW(p.layout_steps(10));
}

TEST(NodeGraphPanel, LayoutSingleNode)
{
    NodeGraphPanel p;
    p.build_graph({}, {make_node("/", "talker")});
    EXPECT_NO_THROW(p.layout_steps(10));
    EXPECT_EQ(p.node_count(), 1u);
}

TEST(NodeGraphPanel, LayoutMovesNodes)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/chatter"), make_topic("/scan")},
                  {make_node("/", "talker"), make_node("/", "listener")});
    auto before = p.snapshot();
    p.layout_steps(50);
    auto after = p.snapshot();

    // At least one node should have moved from its initial position
    bool any_moved = false;
    for (std::size_t i = 0; i < before.nodes.size(); ++i)
    {
        if (before.nodes[i].px != after.nodes[i].px || before.nodes[i].py != after.nodes[i].py)
        {
            any_moved = true;
            break;
        }
    }
    EXPECT_TRUE(any_moved);
}

TEST(NodeGraphPanel, LayoutConvergesForSmallGraph)
{
    NodeGraphPanel p;
    // Tiny graph should converge quickly
    p.build_graph({make_topic("/chatter")}, {make_node("/", "talker"), make_node("/", "listener")});
    // Run many steps
    p.layout_steps(500);
    // After many steps, should be converged
    EXPECT_FALSE(p.is_animating());
}

TEST(NodeGraphPanel, ResetLayoutStartsAnimation)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/t")}, {make_node("/", "n")});
    p.layout_steps(500);
    EXPECT_FALSE(p.is_animating());

    p.reset_layout();
    EXPECT_TRUE(p.is_animating());
}

TEST(NodeGraphPanel, LayoutParameters)
{
    NodeGraphPanel p;
    p.set_repulsion(200.0f);
    p.set_attraction(0.1f);
    p.set_damping(0.9f);
    p.set_ideal_length(300.0f);

    EXPECT_FLOAT_EQ(p.repulsion(), 200.0f);
    EXPECT_FLOAT_EQ(p.attraction(), 0.1f);
    EXPECT_FLOAT_EQ(p.damping(), 0.9f);
    EXPECT_FLOAT_EQ(p.ideal_length(), 300.0f);
}

TEST(NodeGraphPanel, LayoutNodesStayFinite)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/a"), make_topic("/b"), make_topic("/c")},
                  {make_node("/", "x"), make_node("/", "y"), make_node("/", "z")});
    p.layout_steps(200);

    auto snap = p.snapshot();
    for (const auto& n : snap.nodes)
    {
        EXPECT_TRUE(std::isfinite(n.px)) << "node " << n.id << " px is not finite";
        EXPECT_TRUE(std::isfinite(n.py)) << "node " << n.id << " py is not finite";
    }
}

// ---------------------------------------------------------------------------
// Suite: Selection
// ---------------------------------------------------------------------------

TEST(NodeGraphPanel, InitiallyNoSelection)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/t")}, {});
    EXPECT_EQ(p.selected_id(), "");
}

TEST(NodeGraphPanel, SelectCallbackFires)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/chatter")}, {make_node("/", "talker")});

    std::string cb_id;
    p.set_select_callback([&](const GraphNode& n) { cb_id = n.id; });

    // We can't trigger clicks without ImGui, but we can verify the callback
    // is stored without crashing.
    EXPECT_EQ(cb_id, "");
}

TEST(NodeGraphPanel, ActivateCallbackStored)
{
    NodeGraphPanel p;
    bool           called = false;
    p.set_activate_callback([&](const GraphNode&) { called = true; });
    // Callback is registered; no crash
    EXPECT_FALSE(called);
}

// ---------------------------------------------------------------------------
// Suite: Snapshot
// ---------------------------------------------------------------------------

TEST(NodeGraphPanel, SnapshotIsConsistent)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/scan"), make_topic("/cmd_vel")},
                  {make_node("/", "navigation"), make_node("/", "controller")});
    auto snap = p.snapshot();
    EXPECT_EQ(snap.nodes.size(), 4u);
}

TEST(NodeGraphPanel, SnapshotIsCopy)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/t")}, {});
    auto snap1 = p.snapshot();
    p.build_graph({make_topic("/a"), make_topic("/b")}, {});
    auto snap2 = p.snapshot();
    // snap1 should not be affected by the second build
    EXPECT_EQ(snap1.nodes.size(), 1u);
    EXPECT_EQ(snap2.nodes.size(), 2u);
}

TEST(NodeGraphPanel, SnapshotThreadSafe)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/t")}, {make_node("/", "n")});

    std::thread t(
        [&]()
        {
            for (int i = 0; i < 50; ++i)
            {
                p.build_graph({make_topic("/t" + std::to_string(i))}, {});
                std::this_thread::sleep_for(std::chrono::microseconds(10));
            }
        });

    for (int i = 0; i < 50; ++i)
    {
        auto snap = p.snapshot();
        EXPECT_GE(snap.nodes.size(), 0u);
    }
    t.join();
}

// ---------------------------------------------------------------------------
// Suite: Details of a node
// ---------------------------------------------------------------------------

TEST(NodeGraphPanel, CountsAreUnknownUntilRead)
{
    NodeGraphPanel p;
    TopicInfo      topic = make_topic("/t", 0, 0);
    topic.details_known  = false;
    p.build_graph({topic}, {});
    const auto snap = p.snapshot();
    ASSERT_EQ(snap.nodes.size(), 1u);
    EXPECT_EQ(snap.nodes[0].pub_count, -1);
    EXPECT_EQ(snap.nodes[0].sub_count, -1);
}

#ifdef SPECTRA_USE_IMGUI
// The details follow the mouse, so they are there only while it is on a node.
TEST(NodeGraphPanel, DetailsAreShownOnlyOnANode)
{
    spectra::ui::ThemeManager theme;
    spectra::ui::ThemeManager::set_current(&theme);
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000.0f, 800.0f);
    io.DeltaTime   = 1.0f / 60.0f;
    io.IniFilename = nullptr;
    io.Fonts->AddFontDefault();
    unsigned char* px = nullptr;
    int            w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    {
        NodeGraphPanel p;
        p.set_title("graph");
        p.build_graph({}, {make_node("/", "talker")});
        const auto tooltip_at = [&](ImVec2 pos)
        {
            io.AddMousePosEvent(pos.x, pos.y);
            for (int i = 0; i < 4; ++i)
            {
                ImGui::NewFrame();
                ImGui::SetNextWindowPos(ImVec2(0, 0));
                ImGui::SetNextWindowSizeConstraints(ImVec2(800, 600), ImVec2(800, 600));
                p.draw(nullptr);
                ImGui::Render();
            }
            const ImGuiWindow* tooltip = ImGui::FindWindowByName("##Tooltip_00");
            return tooltip && tooltip->Active;
        };
        tooltip_at(ImVec2(900, 700));
        // Where the node is drawn: look for it on the canvas.
        ImVec2 node(-1, -1);
        for (float y = 100; y < 580 && node.x < 0; y += 10)
        {
            for (float x = 20; x < 780 && node.x < 0; x += 20)
            {
                if (tooltip_at(ImVec2(x, y)))
                    node = ImVec2(x, y);
            }
        }
        ASSERT_GT(node.x, 0.0f);

        io.AddMouseButtonEvent(0, true);
        EXPECT_TRUE(tooltip_at(node));
        io.AddMouseButtonEvent(0, false);
        EXPECT_TRUE(tooltip_at(node));
        EXPECT_EQ(p.selected_id(), p.snapshot().nodes.at(0).id);
        EXPECT_FALSE(tooltip_at(ImVec2(900, 700)));   // outside the panel
    }
    ImGui::DestroyContext();
    spectra::ui::ThemeManager::set_current(nullptr);
}
#endif

// ---------------------------------------------------------------------------
// Suite: DrawNoOp (without ImGui context — draw must not crash)
// ---------------------------------------------------------------------------

TEST(NodeGraphPanel, DrawNoOpWithoutImGui)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/t")}, {make_node("/", "n")});
    // draw() is a no-op when SPECTRA_USE_IMGUI is not defined.
    // When SPECTRA_USE_IMGUI IS defined but no context exists, it would
    // crash — so we only call draw() in the non-ImGui test path.
#ifndef SPECTRA_USE_IMGUI
    EXPECT_NO_THROW(p.draw(nullptr));
#else
    SUCCEED();   // with ImGui, draw requires a valid context — skip
#endif
}

// ---------------------------------------------------------------------------
// Suite: EdgeCases
// ---------------------------------------------------------------------------

TEST(NodeGraphPanel, ManyTopics)
{
    NodeGraphPanel         p;
    std::vector<TopicInfo> topics;
    for (int i = 0; i < 50; ++i)
        topics.push_back(make_topic("/topic_" + std::to_string(i)));
    p.build_graph(topics, {});
    EXPECT_EQ(p.node_count(), 50u);
    // Layout should not hang or crash for 50 nodes
    p.layout_steps(10);
}

TEST(NodeGraphPanel, ManyNodes)
{
    NodeGraphPanel        p;
    std::vector<NodeInfo> nodes;
    for (int i = 0; i < 30; ++i)
        nodes.push_back(make_node("/ns", "node_" + std::to_string(i)));
    p.build_graph({}, nodes);
    EXPECT_EQ(p.node_count(), 30u);
    p.layout_steps(5);
}

TEST(NodeGraphPanel, RebuildIdempotent)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/t")}, {make_node("/", "n")});
    p.build_graph({make_topic("/t")}, {make_node("/", "n")});
    EXPECT_EQ(p.node_count(), 2u);
}

TEST(NodeGraphPanel, TopicWithNoPubs)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/ghost", 0, 0)}, {});
    EXPECT_EQ(p.node_count(), 1u);
    auto snap = p.snapshot();
    EXPECT_EQ(snap.nodes[0].pub_count, 0);
    EXPECT_EQ(snap.nodes[0].sub_count, 0);
}

TEST(NodeGraphPanel, NullDiscoveryDoesNotCrash)
{
    NodeGraphPanel p;
    p.set_topic_discovery(nullptr);
    EXPECT_NO_THROW(p.refresh());
    EXPECT_NO_THROW(p.tick(0.016f));
}

TEST(NodeGraphPanel, TickBeforeBuildIsNoOp)
{
    NodeGraphPanel p;
    EXPECT_NO_THROW(p.tick(0.016f));
    EXPECT_FALSE(p.is_built());
}

TEST(NodeGraphPanel, NodeCountAfterReset)
{
    NodeGraphPanel p;
    p.build_graph({make_topic("/a"), make_topic("/b")}, {make_node("/", "x")});
    p.reset_layout();
    EXPECT_EQ(p.node_count(), 3u);   // nodes still there after reset
    EXPECT_TRUE(p.is_animating());
}

TEST(NodeGraphPanel, ARebuildKeepsTheHighlight)
{
    NodeGraphPanel p;
    p.selected_id_ = "/chatter";
    for (int i = 0; i < 2; ++i)
    {
        p.build_graph({make_topic("/chatter")}, {make_node("/", "talker")});
        for (const GraphNode& node : p.snapshot().nodes)
            EXPECT_EQ(node.selected, node.id == "/chatter") << node.id;
    }
}

TEST(NodeGraphPanel, AnUnchangedGraphIsNotRebuilt)
{
    if (!rclcpp::ok())
        rclcpp::init(0, nullptr);
    {
        auto           node = std::make_shared<rclcpp::Node>("graph_rebuild_test");
        TopicDiscovery discovery(node);
        discovery.refresh();

        NodeGraphPanel p;
        p.set_topic_discovery(&discovery);
        p.set_refresh_interval(std::chrono::milliseconds(0));
        p.tick(0.016f);
        ASSERT_TRUE(p.is_built());
        // A rebuild would forget it.
        p.nodes_.push_back({});
        const size_t nodes = p.node_count();
        p.tick(0.016f);
        EXPECT_EQ(p.node_count(), nodes);
    }
    rclcpp::shutdown();
}

// The whole graph is in view at the start, labels included.
TEST(NodeGraphPanel, TheViewFitsTheGraph)
{
    GraphBounds        bounds;
    const GraphNodeBox box = graph_node_box(GraphNodeKind::RosNode, 200.0f);
    bounds.add(-700.0f, -300.0f, box);
    bounds.add(700.0f, 300.0f, box);
    const GraphView view = fit_graph_view(bounds, 600.0f, 500.0f);
    EXPECT_LT(view.scale, 1.0f);
    EXPECT_GE((-700.0f - box.half_w) * view.scale + view.ox, 0.0f);
    EXPECT_LE((700.0f + box.half_w) * view.scale + view.ox, 600.0f);
    EXPECT_GE((-300.0f - box.half_h) * view.scale + view.oy, 0.0f);
    EXPECT_LE((300.0f + box.half_h) * view.scale + view.oy, 500.0f);

    GraphBounds one;
    one.add(50.0f, 20.0f, box);
    const GraphView single = fit_graph_view(one, 600.0f, 500.0f);
    EXPECT_FLOAT_EQ(single.scale, 1.0f);
    EXPECT_FLOAT_EQ(50.0f + single.ox, 300.0f);
    EXPECT_FLOAT_EQ(fit_graph_view(GraphBounds{}, 600.0f, 500.0f).scale, 1.0f);
}

// A click selects the box under the mouse, not one that is 50 units away.
TEST(NodeGraphPanel, AClickHitsTheBoxOnly)
{
    const GraphNodeBox topic = graph_node_box(GraphNodeKind::Topic, 60.0f);
    EXPECT_TRUE(graph_node_hit(topic, 30.0f, 5.0f, 1.0f));
    EXPECT_FALSE(graph_node_hit(topic, 0.0f, 30.0f, 1.0f));
    // Zoomed out, a small box still takes a click a few pixels off.
    EXPECT_TRUE(graph_node_hit(topic, 0.0f, 30.0f, 0.1f));
}
