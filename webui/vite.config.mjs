import { defineConfig } from 'vite';

import { createHtmlPlugin } from 'vite-plugin-html';
import { viteSingleFile } from 'vite-plugin-singlefile';
import { cssUrlFixPlugin } from './vite-plugin-fix-css-assets.mjs';

export default defineConfig({
	server: {
		proxy: {
			'/': {
				target: 'http://127.0.0.1:11111',
				rewrite: (path) => path.replace('/', '/aaa'),
				changeOrigin: true,
				bypass(req) {
					const path = req.url.split('?')[0]

					// 只有「根路径 + POST」交给后端
					if (req.method === 'POST' && path === '/') {
						return undefined            // → 走 proxy
					}

					// 其余全部原样交回 Vite（index.html / 模块 / 静态资源 / HMR）
					return req.url
				},
			},
		}
	},
	plugins: [
		cssUrlFixPlugin(),
		viteSingleFile(),
		createHtmlPlugin({
        	minify: true,
    	}),
	],
	build: {
		cssCodeSplit: false,
		assetsInlineLimit: 100000000,
		minify: 'terser',
		terserOptions: {
			compress: {
				// 危险操作：仅当确定没有动态属性访问、没有依赖外部API字段时才开启
				properties: {
					properties: true,
				},
			},
			mangle: {
				properties: {
					regex: /.*/,
				}
			}
		}
	},
	define: {
		__APP_VERSION__: JSON.stringify(process.env.APP_VERSION || 'dev'),
	}
});