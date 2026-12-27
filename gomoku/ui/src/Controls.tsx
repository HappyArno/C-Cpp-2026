import { BLACK, WHITE } from './game';
import type { Game } from './useGame';
import type { Limit, Limits } from './useLimits';
import './Controls.css';

const timePresets = [0, 200, 500, 1000, 2000];
const nodePresets = [0, 10000, 30000, 100000, 1000000];
const sides = [BLACK, WHITE] as const;

function statusText({ phase, human }: Game) {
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

function Status({ game, valid }: { game: Game; valid: boolean }) {
    const { phase, human, position } = game;
    const side = position.over ? (position.winner ?? human) : position.turn;
    return (<section className="status-panel">
        <div className="status" data-phase={phase.kind}>
            <span className="stone" data-side={side} />
            <div className="status-text">
                <h2 role="status">{statusText(game)}</h2>
                <span className="note">你执{human === BLACK ? '黑' : '白'}</span>
            </div>
            <div className="status-actions">
                <span className="move-count">{game.ply} 手</span>
                {phase.kind === 'thinking' && (
                    <button type="button" className="control" onClick={game.stop}>
                        停止搜索
                    </button>
                )}
                {(phase.kind === 'idle' || phase.kind === 'failed') && (
                    <button type="button" className="control" disabled={!valid} onClick={game.resume}>
                        {phase.kind === 'failed' ? '重试' : '重新搜索'}
                    </button>
                )}
            </div>
        </div>
        {phase.kind === 'failed' && (
            <p className="error" role="alert">{phase.message}</p>
        )}
    </section>);
}

type IntegerFieldProps = {
    label: string;
    presets: number[];
    field: Limit;
};

function IntegerField({ label, presets, field }: IntegerFieldProps) {
    return (<div className="limit-field">
        <label className="row field-label">
            {label}
            <input
                inputMode="numeric"
                value={field.value}
                onChange={event => field.onChange(event.target.value)}
                aria-invalid={field.parsed === null}
            />
        </label>
        <div className="presets" role="group">
            {presets.map(n => (
                <button
                    key={n}
                    type="button"
                    aria-pressed={field.parsed === n}
                    onClick={() => field.onChange(String(n))}>
                    {n === 0 ? '不限' : n >= 10000 ? n / 10000 + ' 万' : n}
                </button>
            ))}
        </div>
    </div>);
}

export function Controls({ game, limits }: { game: Game; limits: Limits }) {
    const valid = limits.options !== null;
    return (<>
        <Status game={game} valid={valid} />
        <section className="settings">
            <h2>搜索限制</h2>
            <IntegerField label="思考时间 (ms)" presets={timePresets} field={limits.time} />
            <IntegerField label="节点上限" presets={nodePresets} field={limits.nodes} />
            {!valid && (
                <p className="error">请输入有效的非负整数，0 表示不限。</p>
            )}
        </section>
        <section className="game-actions">
            <button type="button" className="action" disabled={!game.canUndo} onClick={game.undo}>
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
                        <button key={side} type="button" className="action"
                            disabled={!valid} onClick={() => game.newGame(side)}>
                            <span className="stone" data-side={side} />
                            {side === BLACK ? '执黑开局' : '执白开局'}
                        </button>
                    ))}
                </div>
            </div>
        </section>
    </>);
}
