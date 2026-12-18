#pragma once

#include "scalar.hpp"
#include <worldloom/core/common_schema.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::apps::computation {

// Samples are cell-centred, west to east then north to south. The first
// frame starts at epoch. A periodic stack interpolates through its last seam.
class RasterField {
    using Value=core::Value;
    using Scalar=kernel::PropertyValue;
    std::vector<std::uint8_t> data_;
    std::array<double,256> values_{};
    std::vector<double> north_,south_;
    int width_{},height_{},frames_{1};
    double period_{},epoch_{};
    bool sphere_{},torus_{},nearest_{};

    static bool Real(const Value& input,double& out) {
        Scalar n;
        if (!typed::FromJson(input,n) || !n.IsNumeric() || !typed::Valid(n)) return false;
        out=typed::Real(n);
        return true;
    }
    static bool ReadLength(const Value& doc,const char* key,int& value,int high) {
        const auto* raw=core::Member(doc,key);
        const auto* n=raw?std::get_if<core::Decimal>(&raw->data):nullptr;
        std::int64_t parsed{};
        if (!n || !core::ParseJsonInteger(n->text,parsed) || parsed<=0 || parsed>high) return false;
        value=static_cast<int>(parsed);
        return true;
    }
    static int Digit(unsigned char ch) {
        if (ch>='A' && ch<='Z') return ch-'A';
        if (ch>='a' && ch<='z') return ch-'a'+26;
        if (ch>='0' && ch<='9') return ch-'0'+52;
        return ch=='+'?62:ch=='/'?63:-1;
    }
    bool Append(std::string_view block,std::size_t count) {
        if (block.empty() || block.size()%4 || block.size()>65536) return false;
        for (std::size_t i=0;i<block.size();i+=4) {
            const auto a=Digit(block[i]),b=Digit(block[i+1]),c=Digit(block[i+2]),d=Digit(block[i+3]);
            if (a<0 || b<0 || data_.size()>=count) return false;
            data_.push_back(static_cast<std::uint8_t>((a<<2)|(b>>4)));
            if (c<0) return block[i+2]=='=' && block[i+3]=='=' && i+4==block.size() && (b&15)==0;
            if (data_.size()>=count) return false;
            data_.push_back(static_cast<std::uint8_t>(((b&15)<<4)|(c>>2)));
            if (d<0) return block[i+3]=='=' && i+4==block.size() && (c&3)==0;
            if (data_.size()>=count) return false;
            data_.push_back(static_cast<std::uint8_t>(((c&3)<<6)|d));
        }
        return true;
    }
    static int Address(int value,int size,bool wrap) {
        return wrap?(value%size+size)%size:std::clamp(value,0,size-1);
    }
    double At(int frame,int x,int y) const {
        const auto row=frame*height_+Address(y,height_,torus_);
        return values_[data_[static_cast<std::size_t>(row)*width_+Address(x,width_,sphere_||torus_)]];
    }
    double Frame(int frame,double x,double y) const {
        if (nearest_) return At(frame,static_cast<int>(std::floor(x+0.5)),static_cast<int>(std::floor(y+0.5)));
        const auto i=static_cast<int>(std::floor(x)),j=static_cast<int>(std::floor(y));
        const auto row=[&](int k){return std::lerp(At(frame,i,k),At(frame,i+1,k),x-i);};
        if (sphere_ && y<0) return std::lerp(north_[frame],row(0),std::clamp(2*y+1,0.,1.));
        if (sphere_ && y>height_-1)
            return std::lerp(south_[frame],row(height_-1),std::clamp(2*(height_-y)-1,0.,1.));
        return std::lerp(row(j),row(j+1),y-j);
    }
public:
    bool Load(const Value& source,std::string_view projection,Value::Object& metadata,std::string& error) {
        const auto fail=[&](const char* message){error=message;return false;};
        if (!ReadLength(source,"width",width_,8192) || !ReadLength(source,"height",height_,8192) ||
            (core::Member(source,"frames") && !ReadLength(source,"frames",frames_,512))) return fail("栅格宽高或帧数无效");
        const auto cells=static_cast<std::size_t>(frames_)*height_*width_;
        if (cells>786432) return fail("单个栅格的采样总数超过 786432");
        const auto* raw=core::Member(source,"blocks");
        const auto* blocks=raw?std::get_if<Value::Array>(&raw->data):nullptr;
        if (!blocks || blocks->empty() || blocks->size()>1024) return fail("请按行提供 Base64 栅格数据块");
        data_.reserve(cells);
        for (const auto& block:*blocks) {
            const auto* encoded=std::get_if<std::string>(&block.data);
            if (!encoded || !Append(*encoded,cells)) return fail("栅格数据块编码或长度错误");
        }
        if (data_.size()!=cells) return fail("数据块总长度与宽、高和帧数不相符");
        double scale=1,bias=0;
        Value::Object details;
        for (const auto& [key,value]:std::get<Value::Object>(source.data)) {
            if (key=="blocks" || key=="levels") continue;
            if (key=="scale" || key=="bias" || key=="epoch" || key=="period") {
                if (!Real(value,key=="scale"?scale:key=="bias"?bias:key=="epoch"?epoch_:period_))
                    return fail("栅格换算或时间参数不是有效数值");
            } else if (key=="interpolation") {
                if (value!=Value("linear") && value!=Value("nearest")) return fail("未知的栅格插值方式");
                nearest_=value==Value("nearest");
            } else if (key=="source") {
                const auto* citation=std::get_if<std::string>(&value.data);
                if (!citation || !core::ValidUtf8(*citation,512)) return fail("栅格数据来源应在 512 字内");
            } else if (key!="width" && key!="height" && key!="frames") return fail("未知的栅格字段");
            details.emplace_back(key,value);
        }
        if ((frames_>1 && period_<=0) || (frames_==1 && (core::Member(source,"period") || core::Member(source,"epoch"))))
            return fail("周期栅格需声明正周期，单帧栅格不能带时序参数");
        if (const auto* table=core::Member(source,"levels")) {
            const auto* entries=std::get_if<Value::Array>(&table->data);
            if (!entries || entries->size()!=values_.size() || core::Member(source,"scale") || core::Member(source,"bias"))
                return fail("请设置 256 个索引值或使用线性换算");
            for (std::size_t i=0;i<values_.size();++i)
                if (!Real((*entries)[i],values_[i])) return fail("栅格索引表含无效读数");
        } else {
            for (std::size_t i=0;i<values_.size();++i) {
                values_[i]=static_cast<double>(i)*scale+bias;
                if (!typed::Valid(Scalar(values_[i]))) return fail("栅格换算超出精度范围");
            }
        }
        sphere_=projection=="sphere";
        torus_=projection=="torus";
        if (sphere_) {
            north_.resize(frames_);south_.resize(frames_);
            for (int frame=0;frame<frames_;++frame) for (int x=0;x<width_;++x) {
                north_[frame]+=At(frame,x,0)/width_;
                south_[frame]+=At(frame,x,height_-1)/width_;
            }
        }
        metadata.emplace_back("raster",Value(std::move(details)));
        return true;
    }

    [[nodiscard]] double Read(double u,double v,core::i64 time) const {
        const auto x=u*width_-.5,y=v*height_-.5;
        if (frames_==1) return Frame(0,x,y);
        auto phase=std::fmod(static_cast<double>(time)-epoch_,period_)/period_;
        if (phase<0) phase+=1.;
        const auto moment=phase*frames_;
        const auto frame=static_cast<int>(moment)%frames_;
        const auto weight=moment-std::floor(moment);
        if (nearest_) return Frame((frame+(weight>=.5?1:0))%frames_,x,y);
        return std::lerp(Frame(frame,x,y),Frame((frame+1)%frames_,x,y),weight);
    }
};
} // namespace worldloom::apps::computation
