import { useState, useEffect, useRef, Fragment } from "react";
import "./index.css";
import "./Board.css";
import "./Controls.css";
import "./Stats.css";
export interface EngineOptions {
    timeout: number,
    node_limit: number,
};
export interface EngineResult {
    move: number,
    score: number,
    depth: number,
    nodes: number,
    evals: number,
    hits: number,
    leaf_hits: number,
    proof: number,
    elapsed_ms: number,
    interrupted: boolean,
    // options: EngineOptions, // 供前端使用
};
export async function think(
    board: number[],
    options: EngineOptions,
    signal: AbortSignal,
): Promise<EngineResult> {
    const response = await fetch('/api/think', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ board, ...options }),
        signal,
    });
    const data = await response.json().catch(() => null);
    if (!response.ok)
        throw new Error(data?.error || `请求失败（HTTP ${response.status}），请检查引擎服务`);
    if (!data || !Number.isInteger(data.move) || board[data.move] !== 0)
        throw new Error('引擎未返回合法落点')
    // return { ...data, options };
    return data;
}
export const SIZE = 15
export const BLACK = 1
export const WHITE = 2
export type Side = typeof BLACK | typeof WHITE
export interface Move {
    pos: number
    result?: EngineResult
}
// 通过棋子数推断轮到哪一方了
export function sideAtPly(ply: number): Side {
    return ply % 2 === 0 ? BLACK : WHITE;
}
// 一维整数坐标转二维字符串坐标
export function coordinate(pos: number): string {
    const col = String.fromCharCode(65 + pos % SIZE);
    return col + (SIZE - Math.floor(pos / SIZE));
}
// 检查最后一手是否胜利，胜利的话返回胜利棋子的集合
function winningStones(board: number[], pos: number): Set<number> {
    const row = Math.floor(pos / SIZE);
    const col = pos % SIZE;
    const winning = new Set<number>();
    for (const [dr, dc] of [[1, 0], [0, 1], [1, 1], [1, -1]]) {
        const line = [pos];
        for (const direction of [-1, 1]) {
            let r = row + dr * direction;
            let c = col + dc * direction;
            while (r >= 0 && r < SIZE && c >= 0 && c < SIZE && board[r * SIZE + c] === board[pos]) {
                line.push(r * SIZE + c);
                r += dr * direction;
                c += dc * direction;
            }
        }
        if (line.length >= 5)
            line.forEach(p => winning.add(p));
    }
    return winning;
}
// 通过棋谱算出局面
export function positionFromMoves(moves: Move[]) {
    const board = Array<number>(SIZE * SIZE).fill(0);
    moves.forEach(({ pos }, i) => { board[pos] = sideAtPly(i) });
    const last = moves.at(-1)?.pos; // 使用moves[moves.length - 1]的话TS无法推导出可能为undefined
    const winning = last === undefined ? new Set<number>() : winningStones(board, last);
    const winner = winning.size ? sideAtPly(moves.length - 1) : null;
    const over = winner !== null || moves.length === board.length;
    return { board, last, winning, winner, over, turn: sideAtPly(moves.length) };
}
export type Position = ReturnType<typeof positionFromMoves>;
type Props = {
    game: Position,
    playable: boolean,
    onPlay: (pos: number) => void,
}
const axis = Array.from({ length: SIZE }, (_, i) => i);
const stars = new Set([48, 56, 112, 168, 176]);
export function Board({ game, playable, onPlay }: Props) {
    return (<div className="board">
        {axis.map(i => {
            const offset = `${100 * (i + 1) / (SIZE + 1)}%`
            return (
                <Fragment key={i}>
                    {/* 配置横线 */}
                    <div className="rank" style={{ top: offset }}>
                        <span>{SIZE - i}</span>
                    </div>
                    {/* 配置竖线 */}
                    <div className="file" style={{ left: offset }}>
                        <span>{String.fromCharCode(65 + i)}</span>
                    </div>
                </Fragment>
            )
        })}
        <div className="intersections" data-side={game.turn}>
            {game.board.map((cell, pos) => {
                return (
                    <button
                        key={pos}
                        type="button"
                        className="intersection"
                        disabled={!playable || cell !== 0}
                        onClick={() => onPlay(pos)}>
                        {stars.has(pos) && <span className="star" />}
                        {cell !== 0 && (
                            <span className="stone" data-side={cell}>
                                {game.winning.has(pos) ? <i className="win" /> : pos === game.last && <i className="last" />}
                            </span>
                        )}
                    </button>
                );
            })}
        </div>
    </div>);
}
// 解析非负安全整数，确保数值在JS中精确表示，且不会超出C++的int64_t或uint64_t的范围
function parseSafeInteger(value: string): number | null {
    if (!/^\d+$/.test(value))
        return null;
    const n = Number(value);
    return Number.isSafeInteger(n) ? n : null
}
type IntegerFieldProps = {
    label: string,
    presets: number[],
    value: string,
    onChange: (value: string) => void,
    invalid: boolean,
}
function IntegerField({ label, presets, value, onChange, invalid }: IntegerFieldProps) {
    return (<div className="limit-field">
        <label className="row field-label">
            {label}
            <input
                inputMode="numeric"
                value={value}
                onChange={event => onChange(event.target.value)}
                aria-invalid={invalid}
            />
        </label>
        <div className="presets" role="group">
            {presets.map(n => (
                <button
                    key={n}
                    type="button"
                    aria-pressed={!invalid && Number(value) === n}
                    onClick={() => onChange(String(n))}>
                    {n === 0 ? '不限' : n >= 10000 ? n / 10000 + ' 万' : n}
                </button>
            ))}
        </div>
    </div>);
}
function Stats({ result, ply }: { result: EngineResult | undefined, ply: number }) {
    const number = (n: number) => Number.isFinite(n) ? n.toLocaleString('zh-CN') : '—';
    const score = result?.depth ? (result.score > 0 ? '+' : '') + number(result.score) : '—';
    return (
        <section className="stats">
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
        </section>
    )
}
type EngineState =
    | { kind: 'idle' }
    | { kind: 'thinking' }
    | { kind: 'failed', message: string };
const timePresets = [0, 200, 500, 1000, 2000];
const nodePresets = [0, 10000, 30000, 100000, 1000000];
const sides = [BLACK, WHITE] as const;
export default function App() {
    useEffect(() => { document.title = '五子棋' }, []);

    const [time, setTime] = useState('500');
    const [nodes, setNodes] = useState('0');
    const timeout = parseSafeInteger(time);
    const node_limit = parseSafeInteger(nodes);
    const options = timeout !== null && node_limit !== null ? { timeout, node_limit } : null;

    const [human, setHuman] = useState<Side>(BLACK);
    const [moves, setMoves] = useState<Move[]>([]);
    const [engine, setEngine] = useState<EngineState>({ kind: 'idle' });
    const active = useRef<AbortController | null>(null);
    const game = positionFromMoves(moves);
    function getPhase() {
        if (game.over)
            return { kind: 'over', winner: game.winner } as const;
        if (game.turn === human)
            return { kind: 'player' } as const;
        // if (engine.kind === 'idle')
        //     return { kind: 'stopped' } as const;
        return engine;
    }
    const phase = getPhase();

    useEffect(() => () => {
        active.current?.abort();
        active.current = null;
    }, []);
    function finishSearch(state: Exclude<EngineState, { kind: 'thinking' }> = { kind: 'idle' }) {
        active.current = null;
        setEngine(state);
    }
    async function search(history: Move[]) {
        if (!options || active.current)
            return;
        const game = positionFromMoves(history);
        if (game.over)
            return;
        const request = new AbortController();
        active.current = request;
        setEngine({ kind: "thinking" });
        try {
            const result = await think(game.board, options, request.signal);
            if (request.signal.aborted || active.current !== request)
                return;
            setMoves([...history, { pos: result.move, result }]);
            finishSearch();
        }
        catch (cause) {
            if (request.signal.aborted || active.current !== request)
                return;
            const message = cause instanceof Error ? cause.message : "无法连接引擎";
            finishSearch({ kind: "failed", message })
        }
    }
    function stop() {
        const request = active.current;
        finishSearch();
        request?.abort();
    }
    function newGame(side: Side) {
        stop();
        setHuman(side);
        setMoves([]);
        if (side !== BLACK)
            search([]);
    }
    function play(pos: number) {
        if (phase.kind !== 'player' || !options || game.board[pos] !== 0)
            return;
        const history = [...moves, { pos }];
        setMoves(history);
        search(history);
    }
    const enginePlayedLast = !!moves[moves.length - 1]?.result;
    const undoIndex = moves.length - (enginePlayedLast ? 2 : 1);
    function undo() {
        if (undoIndex < 0)
            return;
        stop();
        setMoves(moves.slice(0, undoIndex));
    }
    const lastSearch = enginePlayedLast ? moves.length : Math.max(0, moves.length - 1);
    const lastSearchResult = lastSearch > 0 ? moves[lastSearch - 1].result : undefined;

    function status() {
        switch (phase.kind) {
            case 'player':
                return '轮到你落子';
            case 'thinking':
                return '引擎思考中';
            case 'idle':
                return '搜索已停止';
            case 'failed':
                return '引擎请求失败';
            case 'over':
                if (phase.winner === null)
                    return '和棋';
                return phase.winner === human ? '你赢了' : '引擎获胜';
        }
    }

    return (<main className="gomoku">
        <header className="app-header">
            <h1>五子棋</h1>
        </header>
        <div className="layout">
            <Board
                game={game}
                playable={phase.kind === 'player' && !!options}
                onPlay={play}
            />
            <aside className="panel">
                <section className="status-panel">
                    <div className="status" data-phase={phase.kind}>
                        <span className="stone"
                            data-side={game.over ? (game.winner ?? human) : game.turn} />
                        <div className="status-text">
                            <h2 role="status">{status()}</h2>
                            <span className="note">你执{human === BLACK ? '黑' : '白'}</span>
                        </div>
                        <div className="status-actions">
                            <span className="move-count">{moves.length} 手</span>
                            {phase.kind === 'thinking' && (
                                <button type="button" className="control" onClick={stop}>
                                    停止搜索
                                </button>
                            )}
                            {(phase.kind === 'idle' || phase.kind === 'failed') && (
                                <button type="button" className="control"
                                    disabled={!options} onClick={() => search(moves)}>
                                    {phase.kind === 'failed' ? '重试' : '重新搜索'}
                                </button>
                            )}
                        </div>
                    </div>
                    {phase.kind === 'failed' && (
                        <p className="error" role="alert">{phase.message}</p>
                    )}
                </section>
                <section className="settings">
                    <h2>搜索限制</h2>
                    <IntegerField
                        label="思考时间 (ms)" presets={timePresets}
                        value={time} onChange={setTime} invalid={timeout === null}
                    />
                    <IntegerField
                        label="节点上限" presets={nodePresets}
                        value={nodes} onChange={setNodes} invalid={node_limit === null}
                    />
                    {!options && (
                        <p className="error">请输入有效的非负整数，0 表示不限。</p>
                    )}
                </section>
                <section className="game-actions">
                    <button type="button" className="action"
                        disabled={undoIndex < 0} onClick={undo}>
                        <span className="action-icon">↶</span>
                        悔棋
                    </button>
                    <div className="new-game">
                        <h2 className="section-heading">
                            <span className="action-icon">↻</span>
                            新对局
                        </h2>
                        <div className="sides" role="group">
                            {sides.map(side => (
                                <button key={side} type="button"
                                    className="action"
                                    disabled={!options} onClick={() => newGame(side)}>
                                    <span className="stone" data-side={side} />
                                    {side === BLACK ? '执黑开局' : '执白开局'}
                                </button>
                            ))}
                        </div>
                    </div>
                </section>
                <Stats result={lastSearchResult} ply={lastSearch} />
            </aside>
        </div>
    </main>);
}