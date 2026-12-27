import type { EngineResult } from './api';
import { coordinate } from './game';
import './Stats.css';

export function Stats({ result, ply }: { result: EngineResult | undefined; ply: number }) {
    const number = (n: number) => Number.isFinite(n) ? n.toLocaleString('zh-CN') : '—';
    const score = result?.depth ? (result.score > 0 ? '+' : '') + number(result.score) : '—';
    return (<section className="stats">
        <div className="row stats-heading">
            <h2>上次搜索</h2>
            {result && <span className="note">第 {ply} 手 · {coordinate(result.move)}</span>}
        </div>
        <dl>
            <dt>引擎评分</dt><dd>{score}</dd>
            <dt>搜索深度</dt><dd>{result ? result.depth : '—'}</dd>
            <dt>访问节点</dt><dd>{result ? number(result.nodes) : '—'}</dd>
            <dt>实际耗时</dt><dd>{result ? number(result.elapsed_ms) + ' ms' : '—'}</dd>
        </dl>
        {result?.depth === 0 && <p className="note">未完成第一层搜索，采用备用落点。</p>}
        {result && (
            <details>
                <summary>详细统计</summary>
                <dl>
                    <dt>静态评估次数</dt><dd>{number(result.evals)}</dd>
                    <dt>置换表命中</dt><dd>{number(result.hits)}</dd>
                    <dt>叶节点缓存命中</dt><dd>{number(result.leaf_hits)}</dd>
                    <dt>连续冲四节点</dt><dd>{number(result.proof)}</dd>
                </dl>
            </details>
        )}
    </section>);
}
