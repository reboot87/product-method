# 代码模板使用说明

新增一个业务能力时，按以下顺序复制模板并替换 `{{Name}}` / `{{Feature}}` 占位符：

1. `entity.hpp.tmpl` → `include/app/domain/<name>.hpp`：定义实体和值对象，校验不变量。
2. `use_case.hpp.tmpl` → `include/app/application/<feature>_use_case.hpp`：编排用例。
3. `controller.hpp.tmpl` → `include/app/interfaces/<feature>_controller.hpp`：注册路由。

然后在对应目录补 `.cpp` 实现，并在 `CMakeLists.txt` 的 `app_lib` 源文件列表中登记。

注意依赖方向永远是自上而下：
interfaces → application → domain ← infrastructure
其中 infrastructure 实现 domain 定义的接口（依赖倒置），shared 被所有层使用。
