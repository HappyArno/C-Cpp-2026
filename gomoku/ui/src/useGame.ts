import { useEffect, useRef, useState } from 'react';
import { think, type EngineOptions, type EngineResult } from './api';
import { BLACK, WHITE, positionFromMoves, type Side } from './game';

interface Move {
    pos: number;
    result?: EngineResult; // 只有引擎落子才会附带搜索结果
}

type EngineState =
    | { kind: 'idle' }
    | { kind: 'thinking' }
    | { kind: 'failed'; message: string };

type Phase =
    | { kind: 'player' }
    | { kind: 'over'; winner: Side | null }
    | EngineState;

export function useGame(options: EngineOptions | null) {
    const [human, setHuman] = useState<Side>(BLACK);
    const [moves, setMoves] = useState<Move[]>([]);
    const [engine, setEngine] = useState<EngineState>({ kind: 'idle' });
    const active = useRef<AbortController | null>(null);

    // 局面和阶段都由已有数据推导，不再额外保存一份状态
    const position = positionFromMoves(moves);
    const phase: Phase = position.over
        ? { kind: 'over', winner: position.winner }
        : position.turn === human ? { kind: 'player' } : engine;
    const canPlay = phase.kind === 'player' && options !== null;

    useEffect(() => () => {
        active.current?.abort();
        active.current = null;
    }, []);

    async function search(history: Move[]) {
        if (!options || active.current)
            return;
        // 刚落子或刚开局时，当前渲染里的moves仍是旧棋谱
        const next = positionFromMoves(history);
        if (next.over)
            return;
        const request = new AbortController();
        active.current = request;
        setEngine({ kind: 'thinking' });
        try {
            const result = await think(next.board, options, request.signal);
            // 停止、悔棋或重开后，旧请求不能修改棋谱或清除新请求。
            if (active.current !== request)
                return;
            active.current = null;
            setMoves([...history, { pos: result.move, result }]);
            setEngine({ kind: 'idle' });
        } catch (cause) {
            if (active.current !== request)
                return;
            active.current = null;
            const message = cause instanceof Error ? cause.message : '无法连接引擎';
            setEngine({ kind: 'failed', message });
        }
    }

    function stop() {
        const request = active.current;
        active.current = null;
        request?.abort();
        setEngine({ kind: 'idle' });
    }

    function resume() {
        if (phase.kind === 'idle' || phase.kind === 'failed')
            void search(moves);
    }

    function newGame(side: Side) {
        if (!options)
            return;
        stop();
        setHuman(side);
        setMoves([]);
        if (side === WHITE)
            void search([]);
    }

    function play(pos: number) {
        if (!canPlay || position.board[pos] !== 0)
            return;
        const history = [...moves, { pos }];
        setMoves(history);
        void search(history);
    }

    // 悔棋回到玩家上次落子前，执白时不能单独撤销引擎的第一手
    const lastResult = moves.at(-1)?.result;
    const undoIndex = moves.length - (lastResult ? 2 : 1);
    const canUndo = undoIndex >= 0;

    function undo() {
        if (!canUndo)
            return;
        stop();
        setMoves(moves.slice(0, undoIndex));
    }

    // 玩家落子后到引擎应答前，继续显示上一手引擎的统计
    const lastSearch = {
        ply: lastResult ? moves.length : Math.max(0, moves.length - 1),
        result: lastResult ?? moves.at(-2)?.result,
    };

    return {
        position, human, phase, ply: moves.length, lastSearch,
        canPlay, play, canUndo, undo, newGame, stop, resume,
    };
}

export type Game = ReturnType<typeof useGame>;
