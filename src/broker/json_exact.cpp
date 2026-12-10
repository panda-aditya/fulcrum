#include "fulcrum/broker/json_exact.hpp"

#include <stdexcept>
#include <string>
#include <vector>

namespace fulcrum::broker {

namespace {

using json = nlohmann::json;

// Builds a DOM like nlohmann's own SAX DOM parser, but stores every
// number as the text it was written as.
class ExactBuilder : public json::json_sax_t {
public:
    json root;

    bool null() override { return put(nullptr); }
    bool boolean(bool value) override { return put(value); }
    bool number_integer(number_integer_t value) override { return put(std::to_string(value)); }
    bool number_unsigned(number_unsigned_t value) override { return put(std::to_string(value)); }
    bool number_float(number_float_t, const string_t& text) override { return put(text); }
    bool string(string_t& value) override { return put(value); }
    bool binary(binary_t&) override { return false; }

    bool start_object(std::size_t) override {
        json* node = put_container(json::object());
        stack_.push_back(node);
        return true;
    }
    bool key(string_t& name) override {
        pending_key_ = name;
        return true;
    }
    bool end_object() override {
        stack_.pop_back();
        return true;
    }
    bool start_array(std::size_t) override {
        json* node = put_container(json::array());
        stack_.push_back(node);
        return true;
    }
    bool end_array() override {
        stack_.pop_back();
        return true;
    }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception& ex) override {
        error = ex.what();
        return false;
    }

    std::string error;

private:
    std::vector<json*> stack_;
    std::string pending_key_;

    template <class Value>
    bool put(Value&& value) {
        put_container(json(std::forward<Value>(value)));
        return true;
    }

    json* put_container(json value) {
        if (stack_.empty()) {
            root = std::move(value);
            return &root;
        }
        json& parent = *stack_.back();
        if (parent.is_array()) {
            parent.push_back(std::move(value));
            return &parent.back();
        }
        json& slot = parent[pending_key_];
        slot = std::move(value);
        return &slot;
    }
};

} // namespace

nlohmann::json parse_json_exact(std::string_view text) {
    ExactBuilder builder;
    if (!json::sax_parse(text.begin(), text.end(), &builder)) {
        throw std::invalid_argument("json: " + builder.error);
    }
    return std::move(builder.root);
}

} // namespace fulcrum::broker
