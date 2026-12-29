# 五子棋 Web UI

使用 React、TypeScript 和 Vite 实现的五子棋人机对弈界面。

## 开发

在 `ui/` 目录下执行：

```bash
pnpm install --frozen-lockfile
pnpm dev
```

开发服务器会将 `/api` 请求代理到 `http://127.0.0.1:8080`，因此需另外启动 C++ 服务端。可在上一级目录构建并启动服务端（参见[主项目文档](../README.md)），仅调试前端时也可以使用服务端的 `--heuristic --no-ui` 参数，无需训练模型。

## 构建

```bash
pnpm build
```

构建产物位于 `dist/`，可由 C++ 服务端直接托管。完整项目的构建和打包由上一级目录的 `build.py` 负责。

## 版权与许可

### 网站图标

[`public/favicon.png`](./public/favicon.png) 是以初音未来(Hatsune Miku)为原型的像素风格二次创作，使用 ChatGPT 辅助制作。

初音未来的角色原画(© 2007 Crypton Future Media, Inc.)采用 [CC BY-NC 3.0](https://creativecommons.org/licenses/by-nc/3.0/) 许可协议，详见[官方授权说明](https://piapro.net/license)。