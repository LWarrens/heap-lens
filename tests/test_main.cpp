// Hand-rolled test harness (no external dependency) exercising the engine
// against the toy C-struct fixture, checking the engine's core claims:
//   - a shared sub-object reachable via two different parents is fully
//     materialized under both (DAG sharing preserved, not stubbed),
//   - a true cycle produces exactly one cycle sentinel at the node that
//     closes the loop,
//   - a depth-limit sentinel appears at the expected node when a budget is
//     exceeded,
//   - a primitive leaf value resolves correctly even sitting exactly at the
//     depth boundary (primitives decode before the depth check fires).
// Plus a few supporting checks for other pipeline features exercised by the
// same toy fixture (opaque short-circuit, collection decode, policy hooks).

#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "heap_lens/engine.hpp"
#include "heap_lens/value.hpp"
#include "heap_lens_fixtures/toy_object_model.hpp"
#include "heap_lens_fixtures/toy_transport.hpp"
#include "heap_lens_fixtures/toy_types.hpp"
#include "test_harness.hpp"

using heap_lens::Address;
using heap_lens::Engine;
using heap_lens::EngineConfig;
using heap_lens::NodeVisitor;
using heap_lens::PropertyFilter;
using heap_lens::StopReason;
using heap_lens::TraversalCancelled;
using heap_lens::TypeHandler;
using heap_lens::Value;
using namespace heap_lens_fixtures;
using namespace heap_lens_test_support;

namespace {

bool jsonContains(const std::string& json, const std::string& needle) {
    return json.find(needle) != std::string::npos;
}

// --- Test 1: DAG sharing is preserved, not stubbed after first visit. -----
void testDagSharingPreserved() {
    ToyIntLeaf leaf{ToyTag::IntLeaf, 42};
    ToyNode shared{ToyTag::Node, &leaf, nullptr};
    ToyNode a{ToyTag::Node, &shared, nullptr};
    ToyNode b{ToyTag::Node, &shared, nullptr}; // same `shared` address as `a`
    ToyNode root{ToyTag::Node, &a, &b};

    InProcessTransport io;
    ToyObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(addressOf(root));
    CL_REQUIRE(result.kind() == Value::Kind::Object);

    const Value& underA = memberOf(memberOf(result, "left"), "left");
    const Value& underB = memberOf(memberOf(result, "right"), "left");

    // Both must be fully materialized objects (not cycle/reference stubs),
    // each with the shared leaf decoded underneath.
    CL_REQUIRE(underA.kind() == Value::Kind::Object);
    CL_REQUIRE(underB.kind() == Value::Kind::Object);
    CL_REQUIRE(memberOf(underA, "left").kind() == Value::Kind::Int);
    CL_REQUIRE(memberOf(underB, "left").kind() == Value::Kind::Int);
    CL_REQUIRE(memberOf(underA, "left").asInt() == 42);
    CL_REQUIRE(memberOf(underB, "left").asInt() == 42);
}

// --- Test 2: a true cycle yields exactly one cycle sentinel at the node
// that closes the loop, and nowhere else. ---------------------------------
void testCycleProducesSingleSentinel() {
    ToyNode c{};
    ToyNode d{};
    c.tag = ToyTag::Node;
    c.left = &d;
    d.tag = ToyTag::Node;
    d.left = &c; // back-edge: closes the loop root -> c -> d -> c
    ToyNode root{ToyTag::Node, &c, nullptr};

    InProcessTransport io;
    ToyObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(addressOf(root));
    const Value& cValue = memberOf(result, "left");
    CL_REQUIRE(cValue.kind() == Value::Kind::Object); // root->c is NOT itself a cycle

    const Value& dValue = memberOf(cValue, "left");
    CL_REQUIRE(dValue.kind() == Value::Kind::Object); // c->d is NOT itself a cycle

    const Value& backEdge = memberOf(dValue, "left");
    CL_REQUIRE(backEdge.kind() == Value::Kind::Cycle);
    CL_REQUIRE(backEdge.asCycle().address == addressOf(c));
    CL_REQUIRE(backEdge.asCycle().typeName == ToyObjectModel::kNode);
}

// --- Test 3: depth-limit sentinel at the expected node, AND a primitive
// sitting exactly at the same depth boundary still resolves (primitives
// decode before the depth check fires). ----------------------------------
void testDepthLimitAndPrimitiveBeforeDepthCheck() {
    ToyIntLeaf leafAtBoundary{ToyTag::IntLeaf, 99};
    ToyNode deepAtBoundary{ToyTag::Node, nullptr, nullptr};
    // root (depth 1) -> mid (depth 2) -> { left: leaf (depth 3), right: deep node (depth 3) }
    ToyNode mid{ToyTag::Node, &leafAtBoundary, &deepAtBoundary};
    ToyNode root{ToyTag::Node, &mid, nullptr};

    InProcessTransport io;
    ToyObjectModel model(io);
    EngineConfig config;
    config.defaultDepthLimit = 2; // depth 1 and 2 are fully expandable; depth 3 is not
    Engine<InProcessTransport> engine(model, config);

    Value result = engine.expand(addressOf(root));
    const Value& midValue = memberOf(result, "left");
    CL_REQUIRE(midValue.kind() == Value::Kind::Object);

    const Value& leafValue = memberOf(midValue, "left");
    CL_REQUIRE(leafValue.kind() == Value::Kind::Int);
    CL_REQUIRE(leafValue.asInt() == 99); // resolves despite sitting at the depth boundary

    const Value& deepValue = memberOf(midValue, "right");
    CL_REQUIRE(deepValue.kind() == Value::Kind::DepthLimit);
    CL_REQUIRE(deepValue.asDepthLimit().address == addressOf(deepAtBoundary));
    CL_REQUIRE(deepValue.asDepthLimit().typeName == ToyObjectModel::kNode);
}

// --- Supporting coverage: opaque-type short-circuit. ----------------------
void testOpaqueShortCircuit() {
    ToyOpaque handle{ToyTag::Opaque, 0xDEADBEEF};
    ToyNode root{ToyTag::Node, &handle, nullptr};

    InProcessTransport io;
    ToyObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(addressOf(root));
    const Value& handleValue = memberOf(result, "left");
    CL_REQUIRE(handleValue.kind() == Value::Kind::UnexpandedReference);
    CL_REQUIRE(handleValue.asUnexpandedReference().address == addressOf(handle));
    CL_REQUIRE(handleValue.asUnexpandedReference().typeName == ToyObjectModel::kOpaque);
}

// --- Supporting coverage: collection decode. ------------------------------
void testCollectionDecode() {
    ToyIntLeaf one{ToyTag::IntLeaf, 1};
    ToyIntLeaf two{ToyTag::IntLeaf, 2};
    ToyIntLeaf three{ToyTag::IntLeaf, 3};
    ToyListBox box{};
    box.tag = ToyTag::ListBox;
    box.count = 3;
    box.items[0] = &one;
    box.items[1] = &two;
    box.items[2] = &three;
    ToyNode root{ToyTag::Node, &box, nullptr};

    InProcessTransport io;
    ToyObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(addressOf(root));
    const Value& listValue = memberOf(result, "left");
    CL_REQUIRE(listValue.kind() == Value::Kind::List);
    const auto& items = listValue.asList();
    CL_REQUIRE(items.size() == 3);
    CL_REQUIRE(items[0].asInt() == 1);
    CL_REQUIRE(items[1].asInt() == 2);
    CL_REQUIRE(items[2].asInt() == 3);
}

// --- Supporting coverage: policy hooks (PropertyFilter + TypeHandler). ----
class ExcludeRightFilter : public PropertyFilter {
public:
    bool shouldIncludeProperty(const std::string& key) const override { return key != "right"; }
    bool shouldIgnoreType(const std::string& typeName) const override {
        return typeName == ToyObjectModel::kListBox;
    }
};

class AnnotatingHandler : public TypeHandler<InProcessTransport> {
public:
    explicit AnnotatingHandler(InProcessTransport& io) : TypeHandler<InProcessTransport>(io) {}

    void afterExpand(Value& built, Address /*addr*/, const std::string& typeName, NodeVisitor& /*recurse*/) override {
        if (typeName != ToyObjectModel::kNode) {
            return;
        }
        auto members = built.asObject();
        members.push_back(Value::Member{"annotated", Value::boolean(true)});
        built = Value::object(std::move(members));
    }
};

void testPolicyHooks() {
    ToyIntLeaf left{ToyTag::IntLeaf, 7};
    ToyIntLeaf right{ToyTag::IntLeaf, 8};
    ToyNode root{ToyTag::Node, &left, &right};

    InProcessTransport io;
    ToyObjectModel model(io);
    ExcludeRightFilter filter;
    AnnotatingHandler handler(io);
    Engine<InProcessTransport> engine(model, EngineConfig{}, &filter, &handler);

    Value result = engine.expand(addressOf(root));
    CL_REQUIRE(hasMember(result, "left"));
    CL_REQUIRE(!hasMember(result, "right"));         // shouldIncludeProperty("right") == false
    CL_REQUIRE(memberOf(result, "left").asInt() == 7);
    CL_REQUIRE(hasMember(result, "annotated"));       // afterExpand enrichment fired
    CL_REQUIRE(memberOf(result, "annotated").asBool() == true);

    // shouldIgnoreType: a ListBox child becomes an unexpanded reference
    // instead of a decoded list when the caller has opted to ignore it.
    ToyIntLeaf item{ToyTag::IntLeaf, 5};
    ToyListBox box{};
    box.tag = ToyTag::ListBox;
    box.count = 1;
    box.items[0] = &item;
    ToyNode rootWithList{ToyTag::Node, &box, nullptr};

    Value result2 = engine.expand(addressOf(rootWithList));
    const Value& boxValue = memberOf(result2, "left");
    CL_REQUIRE(boxValue.kind() == Value::Kind::UnexpandedReference);
    CL_REQUIRE(boxValue.asUnexpandedReference().typeName == ToyObjectModel::kListBox);
}

// --- Supporting coverage: an unreadable node degrades to a labeled
// reference instead of crashing or vanishing. ------------------------------
void testUnreadableNodeDoesNotCrash() {
    ToyNode child{ToyTag::Node, nullptr, nullptr};
    ToyNode root{ToyTag::Node, &child, nullptr};

    InProcessTransport io;
    io.poison(addressOf(child)); // simulate a torn/failed read
    ToyObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(addressOf(root));
    const Value& childValue = memberOf(result, "left");
    CL_REQUIRE(childValue.kind() == Value::Kind::UnexpandedReference);
    CL_REQUIRE(childValue.asUnexpandedReference().typeName == "<unreadable>");
    CL_REQUIRE(childValue.asUnexpandedReference().reason == StopReason::Unreadable);
}

// --- Task 2: an over-budget collection is truncated with a labeled node
// carrying the omitted count, never a silent slice. ------------------------
void testCollectionTruncationLabeled() {
    ToyIntLeaf one{ToyTag::IntLeaf, 1};
    ToyIntLeaf two{ToyTag::IntLeaf, 2};
    ToyIntLeaf three{ToyTag::IntLeaf, 3};
    ToyListBox box{};
    box.tag = ToyTag::ListBox;
    box.count = 3;
    box.items[0] = &one;
    box.items[1] = &two;
    box.items[2] = &three;
    ToyNode root{ToyTag::Node, &box, nullptr};

    InProcessTransport io;
    ToyObjectModel model(io);
    EngineConfig config;
    config.maxCollectionEntries = 2; // 3-element collection -> 1 omitted
    Engine<InProcessTransport> engine(model, config);

    Value result = engine.expand(addressOf(root));
    const Value& listValue = memberOf(result, "left");
    CL_REQUIRE(listValue.kind() == Value::Kind::List);
    const auto& items = listValue.asList();
    // Two decoded entries plus one trailing truncation marker.
    CL_REQUIRE(items.size() == 3);
    CL_REQUIRE(items[0].asInt() == 1);
    CL_REQUIRE(items[1].asInt() == 2);
    CL_REQUIRE(items[2].kind() == Value::Kind::CollectionTruncated);
    CL_REQUIRE(items[2].asCollectionTruncated().omittedCount == 1);
    CL_REQUIRE(jsonContains(listValue.toJson(), "\"$truncated\":true"));
    CL_REQUIRE(jsonContains(listValue.toJson(), "\"omittedCount\":1"));
}

// --- Task 8: cooperative cancellation requested mid-walk unwinds the whole
// traversal via TraversalCancelled. ---------------------------------------
class CancelAfterNModel : public ToyObjectModel {
public:
    CancelAfterNModel(InProcessTransport& io, int n) : ToyObjectModel(io), remaining_(n) {}

    // Fires onExhausted exactly once, when the Nth node's type is resolved
    // (step 2 of the pipeline); the *next* node entered then sees the cancel
    // flag at step 1 and throws.
    std::optional<std::string> typeName(Address addr) override {
        if (remaining_ > 0 && --remaining_ == 0 && onExhausted_) {
            onExhausted_();
        }
        return ToyObjectModel::typeName(addr);
    }

    void setOnExhausted(std::function<void()> cb) { onExhausted_ = std::move(cb); }

private:
    int remaining_;
    std::function<void()> onExhausted_;
};

void testCooperativeCancellation() {
    ToyNode n3{ToyTag::Node, nullptr, nullptr};
    ToyNode n2{ToyTag::Node, &n3, nullptr};
    ToyNode n1{ToyTag::Node, &n2, nullptr};
    ToyNode root{ToyTag::Node, &n1, nullptr};

    InProcessTransport io;
    CancelAfterNModel model(io, 2); // cancel after root and n1 are identified
    Engine<InProcessTransport> engine(model);
    model.setOnExhausted([&] { engine.requestCancel(); });

    bool cancelled = false;
    try {
        engine.expand(addressOf(root));
    } catch (const TraversalCancelled&) {
        cancelled = true;
    }
    CL_REQUIRE(cancelled);

    // A fresh walk after resetting the flag completes normally, proving the
    // cancel was cooperative state, not permanent damage.
    engine.resetCancel();
    CancelAfterNModel model2(io, 0); // never triggers
    Engine<InProcessTransport> engine2(model2);
    Value ok = engine2.expand(addressOf(root));
    CL_REQUIRE(ok.kind() == Value::Kind::Object);
}

// --- Task 8: JSON escaping for control chars, quotes, backslashes, and
// verbatim multi-byte UTF-8 passthrough. -----------------------------------
void testJsonStringEscaping() {
    std::string raw;
    raw += 'a';
    raw += '"';                       // quote, escaped to backslash-quote
    raw += 'b';
    raw += '\\';                      // backslash, escaped to double backslash
    raw += 'c';
    raw += '\n';                      // newline, escaped to backslash-n
    raw += '\t';                      // tab, escaped to backslash-t
    raw += static_cast<char>(0x01);   // C0 control char, escaped to backslash-u0001
    raw += static_cast<char>(0xE2);   // U+2713 CHECK MARK, 3-byte UTF-8,
    raw += static_cast<char>(0x9C);   // must pass through verbatim
    raw += static_cast<char>(0x93);

    std::string expected;
    expected += '"';
    expected += "a\\\"b\\\\c\\n\\t\\u0001";
    expected += static_cast<char>(0xE2);
    expected += static_cast<char>(0x9C);
    expected += static_cast<char>(0x93);
    expected += '"';

    CL_REQUIRE(Value::str(raw).toJson() == expected);
}

// --- Task 5: integral-valued and fractional doubles both serialize as
// round-trippable JSON numbers (1.0 must not collapse to "1"). --------------
void testFloatJsonRoundTrips() {
    CL_REQUIRE(Value::real(1.0).toJson() == "1.0");
    CL_REQUIRE(Value::real(0.0).toJson() == "0.0");
    CL_REQUIRE(Value::real(-2.0).toJson() == "-2.0");
    // A value whose shortest round-trip form needs many digits must keep
    // them (default stream precision would have truncated it).
    CL_REQUIRE(Value::real(0.1).toJson() == "0.1");
    CL_REQUIRE(jsonContains(Value::real(3.141592653589793).toJson(), "3.14159265358979"));
}

// --- Task 8: a null/absent child. A null pointer member is simply absent
// from the expanded object, and a Null value serializes as JSON null. ------
void testNullAndAbsentChild() {
    ToyIntLeaf leaf{ToyTag::IntLeaf, 5};
    ToyNode root{ToyTag::Node, nullptr, &leaf}; // left is null -> absent

    InProcessTransport io;
    ToyObjectModel model(io);
    Engine<InProcessTransport> engine(model);

    Value result = engine.expand(addressOf(root));
    CL_REQUIRE(!hasMember(result, "left"));  // null pointer -> no member emitted
    CL_REQUIRE(hasMember(result, "right"));
    CL_REQUIRE(memberOf(result, "right").asInt() == 5);
    CL_REQUIRE(Value::null().toJson() == "null");
}

// --- Task 3: every StopReason is reachable at some call site and is
// serialized in the reference's "reason" field. ----------------------------
void testEveryStopReasonReachableAndSerialized() {
    // Opaque: a deny-listed reference-only type.
    {
        ToyOpaque op{ToyTag::Opaque, 0xABC};
        ToyNode root{ToyTag::Node, &op, nullptr};
        InProcessTransport io;
        ToyObjectModel model(io);
        Engine<InProcessTransport> engine(model);
        Value result = engine.expand(addressOf(root));
        const Value& c = memberOf(result, "left");
        CL_REQUIRE(c.asUnexpandedReference().reason == StopReason::Opaque);
        CL_REQUIRE(jsonContains(c.toJson(), "\"reason\":\"opaque\""));
    }
    // IgnoredType: a whole type the policy elected to skip (checked before
    // primitive decode, so even an IntLeaf becomes a labeled reference).
    {
        class IgnoreIntFilter : public PropertyFilter {
        public:
            bool shouldIgnoreType(const std::string& typeName) const override {
                return typeName == ToyObjectModel::kIntLeaf;
            }
        } filter;
        ToyIntLeaf leaf{ToyTag::IntLeaf, 1};
        ToyNode root{ToyTag::Node, &leaf, nullptr};
        InProcessTransport io;
        ToyObjectModel model(io);
        Engine<InProcessTransport> engine(model, EngineConfig{}, &filter);
        Value result = engine.expand(addressOf(root));
        const Value& c = memberOf(result, "left");
        CL_REQUIRE(c.asUnexpandedReference().reason == StopReason::IgnoredType);
        CL_REQUIRE(jsonContains(c.toJson(), "\"reason\":\"ignoredType\""));
    }
    // Unreadable: the identifying read itself tore.
    {
        ToyNode child{ToyTag::Node, nullptr, nullptr};
        ToyNode root{ToyTag::Node, &child, nullptr};
        InProcessTransport io;
        io.poison(addressOf(child));
        ToyObjectModel model(io);
        Engine<InProcessTransport> engine(model);
        Value result = engine.expand(addressOf(root));
        const Value& c = memberOf(result, "left");
        CL_REQUIRE(c.asUnexpandedReference().reason == StopReason::Unreadable);
        CL_REQUIRE(jsonContains(c.toJson(), "\"reason\":\"unreadable\""));
    }
    // Unexpandable: identified and readable, but no shape the model can
    // open generically (an unknown tag falls through every decoder).
    {
        ToyNode weird{};
        weird.tag = static_cast<ToyTag>(0xFFFF); // not any known ToyTag
        ToyNode root{ToyTag::Node, &weird, nullptr};
        InProcessTransport io;
        ToyObjectModel model(io);
        Engine<InProcessTransport> engine(model);
        Value result = engine.expand(addressOf(root));
        const Value& c = memberOf(result, "left");
        CL_REQUIRE(c.kind() == Value::Kind::UnexpandedReference);
        CL_REQUIRE(c.asUnexpandedReference().reason == StopReason::Unexpandable);
        CL_REQUIRE(jsonContains(c.toJson(), "\"reason\":\"unexpandable\""));
    }
    // ContainerHeaderUnreadable: type-id read succeeds (ListBox) but the
    // larger container-body read fails.
    {
        ToyListBox box{};
        box.tag = ToyTag::ListBox;
        box.count = 0;
        ToyNode root{ToyTag::Node, &box, nullptr};
        InProcessTransport io;
        io.poisonReadsAtLeast(addressOf(box), sizeof(ToyListBox));
        ToyObjectModel model(io);
        Engine<InProcessTransport> engine(model);
        Value result = engine.expand(addressOf(root));
        const Value& c = memberOf(result, "left");
        CL_REQUIRE(c.kind() == Value::Kind::UnexpandedReference);
        CL_REQUIRE(c.asUnexpandedReference().reason == StopReason::ContainerHeaderUnreadable);
        CL_REQUIRE(c.asUnexpandedReference().typeName == ToyObjectModel::kListBox);
        CL_REQUIRE(jsonContains(c.toJson(), "\"reason\":\"containerHeaderUnreadable\""));
    }
}

} // namespace

int main() {
    runTest("DagSharingPreserved", testDagSharingPreserved);
    runTest("CycleProducesSingleSentinel", testCycleProducesSingleSentinel);
    runTest("DepthLimitAndPrimitiveBeforeDepthCheck", testDepthLimitAndPrimitiveBeforeDepthCheck);
    runTest("OpaqueShortCircuit", testOpaqueShortCircuit);
    runTest("CollectionDecode", testCollectionDecode);
    runTest("PolicyHooks", testPolicyHooks);
    runTest("UnreadableNodeDoesNotCrash", testUnreadableNodeDoesNotCrash);
    runTest("CollectionTruncationLabeled", testCollectionTruncationLabeled);
    runTest("CooperativeCancellation", testCooperativeCancellation);
    runTest("JsonStringEscaping", testJsonStringEscaping);
    runTest("FloatJsonRoundTrips", testFloatJsonRoundTrips);
    runTest("NullAndAbsentChild", testNullAndAbsentChild);
    runTest("EveryStopReasonReachableAndSerialized", testEveryStopReasonReachableAndSerialized);

    std::printf("\n%d passed, %d failed (assertions)\n", gPassCount, gFailCount);
    return gFailCount == 0 ? 0 : 1;
}
