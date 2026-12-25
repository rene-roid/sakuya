import { useState } from 'react';
import { Link, useParams } from 'react-router-dom';
import { useMutation, useQuery, useQueryClient } from '@tanstack/react-query';
import { Images, Pencil, Trash2 } from 'lucide-react';
import type { BoardWithStats } from '@sakuya/shared';
import { api, thumbUrl } from '../lib/api';
import { useFilters } from '../hooks/useFilters';
import { MediaBrowser } from '../components/MediaBrowser';
import { ConfirmDialog } from '../components/ConfirmDialog';
import { LoadError } from '../components/LoadError';
import { toast } from '../components/Toast';

/** Index of user-created boards: cover, item count, rename/delete. */
export function Boards() {
  const queryClient = useQueryClient();
  const { data: boards, error, refetch } = useQuery({ queryKey: ['boards'], queryFn: api.boards });
  const [newName, setNewName] = useState('');

  const createMutation = useMutation({
    mutationFn: () => api.createBoard(newName.trim()),
    onSuccess: (board) => {
      setNewName('');
      queryClient.invalidateQueries({ queryKey: ['boards'] });
      toast(`Board “${board.name}” created`);
    },
  });

  return (
    <div className="fade-in mx-auto max-w-[1400px] px-4 sm:px-8 pb-16 pt-7">
      <h1 className="m-0 text-[22px] font-extrabold glass:text-[24px] glass:font-semibold">Boards</h1>
      <div className="mb-5 mt-1 text-[13px] text-zinc-500">
        Your own collections — add any image or video to a board from its detail view.
      </div>

      <div className="mb-7 flex max-w-[520px] gap-2">
        <input
          value={newName}
          onChange={(e) => setNewName(e.target.value)}
          onKeyDown={(e) => {
            if (e.key === 'Enter' && newName.trim()) createMutation.mutate();
          }}
          placeholder="New board name"
          aria-label="New board name"
          className="flex-1 rounded-field border border-line bg-zinc-900 px-3 py-[7px] text-[13px] text-zinc-100 outline-none placeholder:text-zinc-500 focus:border-line-hover"
        />
        <button
          disabled={!newName.trim() || createMutation.isPending}
          onClick={() => createMutation.mutate()}
          className="cursor-pointer rounded-btn bg-accent px-4 py-[7px] text-[12.5px] font-semibold text-white disabled:opacity-40"
        >
          Create
        </button>
      </div>

      <div className="grid grid-cols-[repeat(auto-fill,minmax(200px,1fr))] gap-4">
        {(boards ?? []).map((board) => (
          <BoardCard key={board.id} board={board} />
        ))}
      </div>
      {error && !boards && <LoadError error={error} onRetry={refetch} />}
      {boards && boards.length === 0 && (
        <div className="flex flex-col items-center justify-center rounded-xl border border-dashed border-line py-16 text-zinc-500">
          <Images size={34} className="mb-2.5 text-zinc-700" />
          <div className="text-sm font-semibold text-zinc-400">No boards yet</div>
          <div className="mt-1 text-[12.5px]">Create one above, then add media to it from the viewer.</div>
        </div>
      )}
    </div>
  );
}

function BoardCard({ board }: { board: BoardWithStats }) {
  const queryClient = useQueryClient();
  const [renaming, setRenaming] = useState(false);
  const [name, setName] = useState(board.name);
  const [confirmDelete, setConfirmDelete] = useState(false);

  const invalidate = () => queryClient.invalidateQueries({ queryKey: ['boards'] });
  const renameMutation = useMutation({
    mutationFn: (value: string) => api.renameBoard(board.id, value),
    onSuccess: () => {
      setRenaming(false);
      invalidate();
    },
  });
  const deleteMutation = useMutation({
    mutationFn: () => api.deleteBoard(board.id),
    onSuccess: () => {
      invalidate();
      toast('Board deleted');
    },
  });

  return (
    <div className="group">
      <Link
        to={`/boards/${board.id}`}
        aria-label={board.name}
        className="relative block aspect-[16/10] w-full overflow-hidden rounded-media border border-line bg-zinc-900 glass:border-white/[0.07] glass:transition-colors glass:hover:border-white/25"
      >
        {board.thumbMediaId ? (
          <img src={thumbUrl(board.thumbMediaId)} alt={board.name} loading="lazy" decoding="async" className="h-full w-full object-cover" />
        ) : (
          <div className="flex h-full w-full items-center justify-center text-zinc-700">
            <Images size={30} />
          </div>
        )}
        <div className="absolute right-2 top-2 rounded-md bg-black/60 px-[7px] py-0.5 text-[10px] font-semibold tracking-[0.4px] text-zinc-200 backdrop-blur">
          {board.itemCount} ITEMS
        </div>
      </Link>
      <div className="mt-2 flex items-center gap-1.5">
        {renaming ? (
          <input
            autoFocus
            value={name}
            onChange={(e) => setName(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter' && name.trim()) renameMutation.mutate(name.trim());
              else if (e.key === 'Escape') setRenaming(false);
            }}
            onBlur={() => setRenaming(false)}
            className="min-w-0 flex-1 rounded-md border border-line-strong bg-zinc-900 px-1.5 py-0.5 text-[13px] font-semibold text-zinc-100 outline-none focus:border-accent"
          />
        ) : (
          <span className="min-w-0 flex-1 truncate text-[13px] font-semibold text-zinc-100" title={board.name}>
            {board.name}
          </span>
        )}
        <button
          title="Rename board"
          aria-label={`Rename ${board.name}`}
          onClick={() => {
            setName(board.name);
            setRenaming(true);
          }}
          className="flex h-[18px] w-[18px] flex-none cursor-pointer items-center justify-center rounded text-zinc-500 opacity-0 [@media(hover:none)]:h-8 [@media(hover:none)]:w-8 hover:bg-white/10 hover:text-zinc-200 focus-visible:opacity-100 group-hover:opacity-100 [@media(hover:none)]:opacity-100"
        >
          <Pencil size={12} />
        </button>
        <button
          title="Delete board"
          aria-label={`Delete ${board.name}`}
          onClick={() => setConfirmDelete(true)}
          className="flex h-[18px] w-[18px] flex-none cursor-pointer items-center justify-center rounded text-zinc-500 opacity-0 [@media(hover:none)]:h-8 [@media(hover:none)]:w-8 hover:bg-rose-500/20 hover:text-rose-400 focus-visible:opacity-100 group-hover:opacity-100 [@media(hover:none)]:opacity-100"
        >
          <Trash2 size={12} />
        </button>
      </div>
      {confirmDelete && (
        <ConfirmDialog
          title="Delete this board?"
          danger
          confirmLabel="Delete"
          body={`“${board.name}” will be removed. The ${board.itemCount} item${
            board.itemCount === 1 ? '' : 's'
          } on it stay in your libraries.`}
          onCancel={() => setConfirmDelete(false)}
          onConfirm={() => deleteMutation.mutate()}
        />
      )}
    </div>
  );
}

/** One board's contents — the library grid, restricted to that board's media. */
export function BoardView() {
  const { id } = useParams();
  const boardId = Number(id);
  const [filters, actions] = useFilters();

  const { data: board } = useQuery({
    queryKey: ['boards', boardId],
    queryFn: () => api.board(boardId),
    enabled: Number.isInteger(boardId),
  });

  return <MediaBrowser title={board?.name ?? '…'} filters={filters} actions={actions} boardId={boardId} />;
}
