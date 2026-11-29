#pragma once
#include "dom.h"

namespace tb {

// Parses an HTML document (UTF-8) into a DOM tree, as the HTML Standard's parser does (13.2): its tokenizer and
// tree construction, scripting enabled (src/html_parser.cpp).
std::unique_ptr<Document> parse_html(std::string_view src, const std::string& url);
// The HTML fragment parsing algorithm (13.4): the nodes that markup makes as the children of `context`
std::vector<std::unique_ptr<Node>> parse_fragment(std::string_view src, const Node* context, bool quirks);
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
// A details element without the open attribute: only its summary is rendered (HTML 15.5.4)
bool closed_details(const Node* n);
void finalize_document(Document& d);

}  // namespace tb
