#pragma once
#include <iostream>
#include <stdexcept>
#include <string>
namespace consumer{
inline unsigned checks=0;
inline void Check(bool result,const char* text,int line){++checks;if(!result)throw std::runtime_error(std::to_string(line)+": "+text);}
inline int Finish(){std::cout<<"checks="<<checks<<" failures=0\n";return 0;}
}
#define CHECK(x) consumer::Check(static_cast<bool>(x),#x,__LINE__)
