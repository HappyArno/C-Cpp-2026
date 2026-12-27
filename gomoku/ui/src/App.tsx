import { useEffect } from 'react';
import { Board } from './Board';
import { Controls } from './Controls';
import { EngineStatus } from './EngineStatus';
import { Stats } from './Stats';
import { useGame } from './useGame';
import { useLimits } from './useLimits';

export default function App() {
    useEffect(() => { document.title = '五子棋'; }, []);

    const limits = useLimits();
    const game = useGame(limits.options);

    return (<main className="gomoku">
        <header className="app-header row">
            <h1>五子棋</h1>
            <EngineStatus searchFailed={game.phase.kind === 'failed'} />
        </header>
        <div className="layout">
            <Board position={game.position} playable={game.canPlay} onPlay={game.play} />
            <aside className="panel">
                <Controls game={game} limits={limits} />
                <Stats {...game.lastSearch} />
            </aside>
        </div>
    </main>);
}
