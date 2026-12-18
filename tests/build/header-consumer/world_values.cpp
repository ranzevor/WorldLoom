#include <worldloom/kernel/world_values.hpp>

int main() {
    // 实际文本副本和表示比较，仅依赖 kernel 声明的传递依赖。
    const worldloom::kernel::PropertyValue text("independent value consumer");
    const worldloom::kernel::PropertyValue copy(text);
    return text == copy && worldloom::kernel::PersistentIdentity{7}.IsValid() ? 0 : 1;
}
