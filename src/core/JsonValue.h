#pragma once
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

namespace rpge::json {
class Value {
public:
    using Array=std::vector<Value>;
    using Object=std::map<std::string,Value,std::less<>>;
    using Storage=std::variant<std::nullptr_t,bool,double,std::string,Array,Object>;
    Value():data_(nullptr){}
    Value(std::nullptr_t):data_(nullptr){}
    Value(bool v):data_(v){}
    Value(double v):data_(v){}
    Value(int v):data_(static_cast<double>(v)){}
    Value(std::string v):data_(std::move(v)){}
    Value(const char* v):data_(std::string(v?v:"")){}
    Value(Array v):data_(std::move(v)){}
    Value(Object v):data_(std::move(v)){}
    bool isNull()const{return std::holds_alternative<std::nullptr_t>(data_);}
    bool isBool()const{return std::holds_alternative<bool>(data_);}
    bool isNumber()const{return std::holds_alternative<double>(data_);}
    bool isString()const{return std::holds_alternative<std::string>(data_);}
    bool isArray()const{return std::holds_alternative<Array>(data_);}
    bool isObject()const{return std::holds_alternative<Object>(data_);}
    bool boolean(bool fallback=false)const{return isBool()?std::get<bool>(data_):fallback;}
    double number(double fallback=0)const{return isNumber()?std::get<double>(data_):fallback;}
    const std::string& string()const{static const std::string empty;return isString()?std::get<std::string>(data_):empty;}
    const Array& array()const{static const Array empty;return isArray()?std::get<Array>(data_):empty;}
    const Object& object()const{static const Object empty;return isObject()?std::get<Object>(data_):empty;}
    Array& array(){return std::get<Array>(data_);}
    Object& object(){return std::get<Object>(data_);}
    const Value* find(std::string_view key)const{
        if(!isObject()) return nullptr;
        auto it=object().find(key);
        return it==object().end()?nullptr:&it->second;
    }
    const Value& operator[](std::string_view key)const{static const Value null;const auto* v=find(key);return v?*v:null;}
    std::string dump()const{return serialize(*this);}
    static bool parse(std::string_view source,Value& out,std::string* error=nullptr){
        Parser p(source);Value candidate;
        if(!p.value(candidate,0)||!p.finished()){if(error)*error=p.error().empty()?"Trailing JSON data":p.error();return false;}
        out=std::move(candidate);return true;
    }
private:
    Storage data_;
    static std::string quote(std::string_view s){
        std::string out="\"";out.reserve(s.size()+2);
        static const char hex[]="0123456789abcdef";
        for(unsigned char c:s){
            switch(c){case '"':out+="\\\"";break;case '\\':out+="\\\\";break;case '\b':out+="\\b";break;case '\f':out+="\\f";break;case '\n':out+="\\n";break;case '\r':out+="\\r";break;case '\t':out+="\\t";break;
            default:if(c<0x20){out+="\\u00";out+=hex[c>>4];out+=hex[c&15];}else out+=static_cast<char>(c);}
        }out+='"';return out;
    }
    static std::string serialize(const Value& v){
        if(v.isNull())return "null";
        if(v.isBool())return v.boolean()?"true":"false";
        if(v.isNumber()){const double n=v.number();if(!std::isfinite(n))return "null";char b[64];auto r=std::to_chars(b,b+sizeof(b),n);return r.ec==std::errc()?std::string(b,r.ptr):"0";}
        if(v.isString())return quote(v.string());
        if(v.isArray()){std::string out="[";bool first=true;for(const auto& x:v.array()){if(!first)out+=',';first=false;out+=serialize(x);}return out+"]";}
        std::string out="{";bool first=true;for(const auto& kv:v.object()){if(!first)out+=',';first=false;out+=quote(kv.first);out+=':';out+=serialize(kv.second);}return out+"}";
    }
    class Parser{
    public:
        explicit Parser(std::string_view s):s_(s){}
        bool finished(){ws();return pos_==s_.size();}
        const std::string& error()const{return error_;}
        bool value(Value& out,unsigned depth){
            if(depth>64) return fail("JSON nesting limit exceeded");
            ws();
            if(pos_>=s_.size()) return fail("Unexpected end of JSON");
            const char c=s_[pos_];
            if(c=='n'){if(!literal("null"))return false;out=Value(nullptr);return true;}
            if(c=='t'){if(!literal("true"))return false;out=Value(true);return true;}
            if(c=='f'){if(!literal("false"))return false;out=Value(false);return true;}
            if(c=='"'){std::string v;if(!string(v))return false;out=Value(std::move(v));return true;}
            if(c=='['){++pos_;Array a;ws();if(take(']')){out=Value(std::move(a));return true;}while(true){Value item;if(!value(item,depth+1))return false;a.push_back(std::move(item));ws();if(take(']'))break;if(!take(','))return fail("Expected ',' in array");}out=Value(std::move(a));return true;}
            if(c=='{'){++pos_;Object o;ws();if(take('}')){out=Value(std::move(o));return true;}while(true){ws();std::string key;if(!string(key))return fail("Expected object key");ws();if(!take(':'))return fail("Expected ':'");Value v;if(!value(v,depth+1))return false;if(!o.emplace(std::move(key),std::move(v)).second)return fail("Duplicate object key");ws();if(take('}'))break;if(!take(','))return fail("Expected ',' in object");}out=Value(std::move(o));return true;}
            return number(out);
        }
    private:
        bool fail(const char* e){if(error_.empty())error_=e;return false;}
        void ws(){while(pos_<s_.size()&&(s_[pos_]==' '||s_[pos_]=='\n'||s_[pos_]=='\r'||s_[pos_]=='\t'))++pos_;}
        bool take(char c){if(pos_<s_.size()&&s_[pos_]==c){++pos_;return true;}return false;}
        bool literal(std::string_view v){if(s_.substr(pos_,v.size())!=v)return fail("Invalid JSON literal");pos_+=v.size();return true;}
        static void utf8(std::string& out,std::uint32_t cp){
            if(cp<=0x7f)out+=static_cast<char>(cp);
            else if(cp<=0x7ff){out+=static_cast<char>(0xc0|(cp>>6));out+=static_cast<char>(0x80|(cp&63));}
            else if(cp<=0xffff){out+=static_cast<char>(0xe0|(cp>>12));out+=static_cast<char>(0x80|((cp>>6)&63));out+=static_cast<char>(0x80|(cp&63));}
            else{out+=static_cast<char>(0xf0|(cp>>18));out+=static_cast<char>(0x80|((cp>>12)&63));out+=static_cast<char>(0x80|((cp>>6)&63));out+=static_cast<char>(0x80|(cp&63));}
        }
        bool hex4(std::uint32_t& cp){cp=0;for(int i=0;i<4;++i){if(pos_>=s_.size())return fail("Truncated unicode escape");char c=s_[pos_++];cp<<=4;if(c>='0'&&c<='9')cp|=c-'0';else if(c>='a'&&c<='f')cp|=c-'a'+10;else if(c>='A'&&c<='F')cp|=c-'A'+10;else return fail("Invalid unicode escape");}return true;}
        bool string(std::string& out){
            if(!take('"'))return false;
            while(pos_<s_.size()){
                unsigned char c=static_cast<unsigned char>(s_[pos_++]);
                if(c=='"') return true;
                if(c<0x20) return fail("Control character inside JSON string");
                if(c!='\\'){out+=static_cast<char>(c);continue;}
                if(pos_>=s_.size())return fail("Truncated string escape");
                switch(s_[pos_++]){
                case '"':out+='"';break;case '\\':out+='\\';break;case '/':out+='/';break;case 'b':out+='\b';break;case 'f':out+='\f';break;case 'n':out+='\n';break;case 'r':out+='\r';break;case 't':out+='\t';break;
                case 'u':{std::uint32_t cp;if(!hex4(cp))return false;if(cp>=0xd800&&cp<=0xdbff){if(pos_+2>s_.size()||s_[pos_]!='\\'||s_[pos_+1]!='u')return fail("Missing low surrogate");pos_+=2;std::uint32_t low;if(!hex4(low)||low<0xdc00||low>0xdfff)return fail("Invalid low surrogate");cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);}else if(cp>=0xdc00&&cp<=0xdfff)return fail("Unexpected low surrogate");utf8(out,cp);break;}
                default:return fail("Invalid string escape");
                }
            }return fail("Unterminated JSON string");
        }
        bool number(Value& out){
            const std::size_t start=pos_;if(take('-')){}
            if(pos_>=s_.size())return fail("Invalid number");
            if(take('0')){}else{if(s_[pos_]<'1'||s_[pos_]>'9')return fail("Invalid JSON value");while(pos_<s_.size()&&s_[pos_]>='0'&&s_[pos_]<='9')++pos_;}
            if(take('.')){if(pos_>=s_.size()||s_[pos_]<'0'||s_[pos_]>'9')return fail("Invalid fraction");while(pos_<s_.size()&&s_[pos_]>='0'&&s_[pos_]<='9')++pos_;}
            if(pos_<s_.size()&&(s_[pos_]=='e'||s_[pos_]=='E')){++pos_;if(pos_<s_.size()&&(s_[pos_]=='+'||s_[pos_]=='-'))++pos_;if(pos_>=s_.size()||s_[pos_]<'0'||s_[pos_]>'9')return fail("Invalid exponent");while(pos_<s_.size()&&s_[pos_]>='0'&&s_[pos_]<='9')++pos_;}
            const std::string text(s_.substr(start,pos_-start));char* end=nullptr;const double n=std::strtod(text.c_str(),&end);if(!end||*end||!std::isfinite(n))return fail("Non-finite or invalid number");out=Value(n);return true;
        }
        std::string_view s_;std::size_t pos_=0;std::string error_;
    };
    friend class Parser;
};
} // namespace rpge::json
