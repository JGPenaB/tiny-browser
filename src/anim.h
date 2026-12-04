#pragma once
// CSS Animations 1 and CSS Transitions 1, for the properties a compositor can run without laying the page out
// again: opacity and transform. They are worked out when the page is painted, from the time each one started.
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "css.h"

namespace tb {

// A timing function (CSS Easing 1): linear, a cubic Bézier curve, or steps
struct Timing {
    enum K : uint8_t { Linear, Cubic, Steps } k = Cubic;
    float x1 = 0.25f, y1 = 0.1f, x2 = 0.25f, y2 = 1;  // ease
    int steps = 1;
    uint8_t stepPos = 1;  // 0 jump-start, 1 jump-end, 2 jump-none, 3 jump-both
    double apply(double t) const;
};
bool parse_timing(std::string_view v, Timing& out);

struct Keyframe {
    float offset = 0;
    bool hasOpacity = false, hasTransform = false, hasTiming = false;
    float opacity = 1;
    std::shared_ptr<const TransformList> transform;  // null: none
    Timing timing;                                   // animation-timing-function inside the keyframe
    std::vector<std::pair<std::string, std::string>> others;  // the other properties' declarations, as written
};
struct Keyframes {
    std::vector<Keyframe> frames;  // in offset order
    bool opacity = false, transform = false, others = false;
};
// One animation of animation-name and the other animation-* lists (CSS Animations 1, 3)
struct AnimationDecl {
    std::string name;
    float duration = 0, delay = 0;  // ms
    float iterations = 1;           // < 0: infinite
    uint8_t direction = 0;          // 0 normal, 1 reverse, 2 alternate, 3 alternate-reverse
    uint8_t fill = 0;               // 0 none, 1 forwards, 2 backwards, 3 both
    bool paused = false;
    Timing timing;
    std::shared_ptr<const Keyframes> frames;  // the @keyframes rule of that name; null when there is none
};
// One transition of the transition-* lists (CSS Transitions 1, 2)
struct TransitionDecl {
    std::string property;  // "all" or a property name
    float duration = 0, delay = 0;
    Timing timing;
};
// What runs on an element: when each animation started, and the transitions under way
struct NodeAnim {
    std::vector<std::pair<std::string, double>> starts;  // animation name, start time (now_ms)
    struct Transition {
        bool transform = false;  // else opacity, unless `property` names another
        float fromOpacity = 1, toOpacity = 1;
        std::shared_ptr<const TransformList> from, to;
        // a property of the others: its values as computed-value text, which styling interpolates (not painting)
        std::string property, fromText, toText;
        uint64_t id = 0;  // (as script knows it: CSSTransition)
        double start = 0;
        // the styling that started it (its transition generation, CSS Transitions 2, 5.1): script lists those of one
        // element by it, then by property name
        double generation = 0;
        float duration = 0, delay = 0;
        Timing timing;
    };
    std::vector<Transition> transitions;
    // what the last styling gave, which a change starts a transition from; for the other properties, their computed
    // values as text, before running transitions (so that those do not start one of their own)
    bool styled = false;
    std::unordered_map<std::string, std::string> lastBase;
    bool generic = false;  // a transition of one of the others runs: the element is styled again each frame
    // what script did to the animations (CSSAnimation, by id): the current time of those that are paused (by
    // animation-play-state or by script), script's pause (true) or play (false) over animation-play-state, and those
    // cancelled, which stay so while their name is in animation-name
    std::unordered_map<std::string, uint64_t> ids;
    std::unordered_map<std::string, double> held;
    std::unordered_map<std::string, bool> playOverride;
    std::vector<std::string> cancelled;
    float lastOpacity = 1;
    std::shared_ptr<const TransformList> lastTransform;
    // for the events: each animation's last iteration seen and phase (0 before, 1 active, 2 after), -1 when not yet
    std::vector<std::pair<int, int>> seen;
};
// When an animation of that name started, as far as its progress goes: one that is paused keeps its current time
double animation_start(const NodeAnim& na, const std::string& name, double now);
uint64_t next_animation_id();
// The animation clock (the document timeline's time, Web Animations 1, 4.4): it stays the same through a task, so that
// what a script sets and then reads agree, and moves on at each task and each frame
double animation_now();
void advance_animation_clock();
// What a PushAnim display item paints with (see DItem)
struct AnimPaint {
    std::shared_ptr<const std::vector<AnimationDecl>> anims;
    NodeAnim state;
    float baseOpacity = 1;
    std::shared_ptr<const TransformList> baseTransform;
    std::shared_ptr<const TransformFn> translate, rotate, scale;  // the element's own, before the transform
    Len origin[2];
    float originZ = 0;
    bool backfaceHidden = false;
    // the parent's perspective (CSS Transforms 2, 7), about the item's border box corner: before the transform
    std::shared_ptr<const Matrix4> perspective;
    bool opacity = false, transform = false;  // which of the two it runs
};
// Two rotations (the rotate property's, or rotate3d()s) a fraction t of the way from a to b (CSS Transforms 2, 16)
TransformFn mix_rotation(const TransformFn& a, const TransformFn& b, double t);
// The values at `now`: opacity, and a transform (null when there is none). False when nothing is running any more
// (so that nothing needs painting again for them).
bool animate(const AnimPaint& a, double now, float& opacity, std::shared_ptr<const TransformList>& transform);
// Progress of one animation at `now` (CSS Animations 1, 4): the phase (0 before, 1 active, 2 after), the
// iteration, and the elapsed time in seconds as the events give it
void animation_phase(const AnimationDecl& d, double start, double now, int& phase, int& iteration, double& elapsed);
// The progress through an animation's current iteration at `now`, with its direction (0 to 1), or false when it has no
// effect then (before or after its active time, with no fill mode that holds it)
bool animation_progress_at(const AnimationDecl& d, double start, double now, double& progress);

}  // namespace tb
