#pragma once
#include "dom.h"

namespace tb {

// Parses an HTML document (UTF-8) into a DOM tree, as the HTML Standard's parser does (13.2): its tokenizer and
// tree construction (src/html_parser.cpp). With scripting disabled, noscript content is markup like any other.
std::unique_ptr<Document> parse_html(std::string_view src, const std::string& url, bool scripting = true);
// The HTML fragment parsing algorithm (13.4): the nodes that markup makes as the children of `context`
std::vector<std::unique_ptr<Node>> parse_fragment(std::string_view src, const Node* context, bool quirks);
// What a parser fed by script tells the host of the document it builds in (document.write(): HTML 8.4.3), so that
// the host keeps up with each change, as with a script's own
struct ParseSink {
    virtual void inserted(Node* parent, size_t index) = 0;  // the child at index came
    virtual void removing(Node* parent, size_t index) = 0;  // the child at index is about to go
    virtual void textAppended(Node* text) = 0;
    virtual void attributeAdded(Node* el, const std::string& name, const std::string& value) = 0;  // the host adds it
    virtual void detached(std::unique_ptr<Node> node) = 0;  // a node the parser took off the tree and is done with
protected:
    ~ParseSink() = default;
};
// A parser a script feeds (HTML 8.4): a script-created parser (document.open()), or the document's own parser
// continued at one of its scripts, for what that script writes (the document is parsed whole before its scripts
// run, so this stands in for the parser stopped there). Its input comes from write() at the insertion point; run()
// parses what there is, stopping where the input stops, at its end once close() was called, or after a script
// element's end tag, for the host to run that script.
class ScriptParser {
public:
    ScriptParser(Document& doc, ParseSink& sink);
    ScriptParser(Document& doc, ParseSink& sink, Node* script);
    ~ScriptParser();
    void write(std::string_view s);
    void close();
    enum class Stop { Pause, Eof, Script };
    Stop run(Node** script);
    // (while a script it stopped for runs, the insertion point is just after that script's end tag)
    size_t position() const;
    size_t insertionPoint() const;  // std::string::npos: none, the end of the input
    void setInsertionPoint(size_t at);
    bool quirks() const;

private:
    struct State;
    std::unique_ptr<State> s_;
};
// How the DOM spells an SVG or MathML element's or attribute's name, which the engine keeps in lower case (ns 1 SVG,
// 2 MathML; other names are returned as they are)
std::string_view foreign_element_name(uint8_t ns, std::string_view lower);
std::string_view foreign_attribute_name(uint8_t ns, std::string_view lower);
// Character references decoded as in an attribute value
void decode_entities(std::string_view s, std::string& out);
// Ids, classes and element positions of a parsed tree; the document's title, base URL and size besides (html.cpp)
void prepare_subtree(Node* root);
// The details element whose summary n is (HTML 4.11.2: its parent's first summary child), or null
Node* details_of_summary(const Node* n);
// The form owner of a form-associated element (HTML 4.10.17.3): the form its form attribute names, else its nearest
// form ancestor
Node* form_owner(Node* n);
// An entry of a form's entry list: a name and a value, or a file input's empty file (no files are chosen here)
struct FormEntry {
    std::string name, value;  // a file's value is its bytes
    bool emptyFile = false;  // (form_entries: a file input's entry, which its chosen files take the place of)
    const Node* face = nullptr;  // a form-associated custom element, whose submission value its script knows
    const Node* control = nullptr;  // the file input of an emptyFile entry
    bool file = false;
    std::string fileName, fileType;
};
// The bodies a form's entry list is sent as (HTML 4.10.21.8): multipart/form-data with the boundary (RFC 7578),
// and text/plain; a random boundary for the first
std::string multipart_form_data(const std::vector<FormEntry>& entries, const std::string& boundary);
std::string text_plain_form(const std::vector<FormEntry>& entries);
std::string form_boundary();
std::string crlf_normalize(std::string_view v);  // line breaks (CR, LF, CRLF) as CRLF
// A form-associated custom element (HTML 4.13.7)
bool form_associated_custom(const Node* e);
// Constructing the entry list (HTML 4.10.21.4) from the controls whose form owner is `form`, in tree order, with the
// submit button that submits it (or null); the formdata event is the script host's
std::vector<FormEntry> form_entries(Node* form, const Node* submitter);
// Whether an element is a submit button (HTML 4.10.2): a button of the Submit Button state, or an input of the Submit
// Button or Image Button state
bool submit_button(const Node* e);
// A form control's user validity (HTML 4.10.20.1), which :user-valid and :user-invalid look at; and every control
// of a form at once (a submission it was tried for)
void set_user_validity(Node* control, bool on);
void form_user_validity(Node* form);
// A focusable area (HTML 6.6.2): an element that can have the focus, by a click or a script, and its tabindex
// (HTML 6.6.3): the value given, else 0 for one focusable by default; INT_MIN for one that is not focusable
bool focusable(const Node* n);
int tab_index(const Node* n);
// A details element without the open attribute: only its summary is rendered (HTML 15.5.4)
bool closed_details(const Node* n);
// An element that shows a nested document (HTML 4.8.5-4.8.7): an iframe, an object with data, an embed with src;
// and the URL attribute it is loaded from (null: none, an iframe's about:blank or srcdoc)
bool frame_host(const Node* n);
const std::string* frame_source(const Node* n);
// An SVG element's reference (SVG 2, 16.1.5): its href, else the older xlink:href (null: neither)
const std::string* svg_href(const Node* n);
// The picture an feImage element draws (Filter Effects 1, 9.15): its reference, unless that is to an element of the
// document (empty: none)
std::string fe_image_source(const Node* n);

// The sandboxing flags of a document (HTML 7.1.5) that this browser acts on: each one set takes that ability away.
// An iframe's sandbox attribute sets all of them but the ones its allow- keywords lift, and a frame's document also
// has its parent document's.
enum SandboxFlag : uint32_t {
    SB_Navigation = 1,               // navigating windows other than itself, its descendants and its top (no keyword lifts it)
    SB_Popups = 2,                   // opening new top-level windows (allow-popups)
    SB_TopNavigation = 4,            // navigating its top-level window without user activation (allow-top-navigation)
    SB_TopNavigationActivated = 8,   // ... and with it (also allow-top-navigation-by-user-activation)
    SB_Origin = 16,                  // keeping its URL's origin: it gets a new opaque one (allow-same-origin)
    SB_Forms = 32,                   // submitting forms (allow-forms)
    SB_Scripts = 64,                 // running scripts (allow-scripts)
    SB_AutomaticFeatures = 128,      // meta refresh (allow-scripts)
    SB_Modals = 256,                 // alert, confirm, prompt and print (allow-modals)
};
uint32_t parse_sandbox(const std::string& value);  // the flags a sandbox attribute's value sets (HTML 7.1.5)
void finalize_document(Document& d);

// ---- form controls (HTML 4.10): their state lives on the element (Node::control)
std::vector<Node*> select_options(const Node* select);  // a select's list of options (4.10.7), in tree order
std::string option_text(const Node* option);            // its text: stripped and collapsed, scripts left out
std::string option_value(const Node* option);           // its value attribute, else its text
// The value mode of an input (4.10.5.1): 'v' value, 'd' default, 'o' default/on, 'f' filename
char input_value_mode(const Node* input);
std::string input_type(const Node* input);  // its type attribute as a keyword: "text" when it is missing or unknown
// The value: an input's (sanitized, 4.10.5.1), a textarea's raw value, a select's first selected option's, an option's
std::wstring control_value(const Node* n);
// Sets the value as a script or the user does: the dirty value flag is set (a select selects the first option with it)
void set_control_value(Node* n, const std::wstring& value);
std::wstring& edited_value(Node* n);  // the value the user is typing into (its dirty value flag set)
bool control_checked(const Node* input);
void set_control_checked(Node* input, bool on);  // the dirty checkedness flag is set
// An option's selectedness. In a select that shows one option and allows one, exactly one option is selected when
// there is one that can be (the selectedness setting algorithm, 4.10.7).
bool option_selected(const Node* option);
void set_option_selected(Node* option, bool on);  // the others of a single select are no longer selected
int selected_index(const Node* select);  // the first selected option's index, or -1
void set_selected_index(Node* select, int index);
// Checking a radio button unchecks the others of its group (4.10.5.1.18): the radio buttons of the same tree, form
// owner and name
void uncheck_radio_group(Node* radio);
void reset_control(Node* n);  // the reset algorithm (4.10.22): what the content attributes say again
// ---- constraint validation (HTML 4.10.20)
bool actually_disabled(const Node* e);  // its disabled attribute, or a disabled fieldset's outside that one's first legend
bool validation_candidate(const Node* e);  // a submittable element that nothing bars from constraint validation
// The ways a control's value is invalid (ValidityState's flags): V_ bits, 0 when it is valid
enum : uint16_t { V_ValueMissing = 1, V_TypeMismatch = 2, V_PatternMismatch = 4, V_TooLong = 8, V_TooShort = 16, V_RangeUnderflow = 32,
                  V_RangeOverflow = 64, V_StepMismatch = 128, V_BadInput = 256, V_CustomError = 512 };
uint16_t control_validity(const Node* e);
bool has_range_limits(const Node* e);  // an input whose type and min or max give its value a range (for :in-range)
// The value of an input of a date, time or number type as a number (4.10.5.1): days and times in milliseconds, months
// since 1970; NaN when it is none
double input_number(const Node* input, const std::string& value);
bool control_indeterminate(const Node* e);  // :indeterminate (Selectors 4, 13.4)
bool rtl_directionality(const Node* e);     // HTML 3.2.6.4: right to left, by dir attributes or the text

}  // namespace tb
