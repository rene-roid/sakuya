/** What a page shows in place of content it could not load. */
export function LoadError({ error, onRetry }: { error: Error; onRetry?: () => void }) {
  return (
    <div role="alert" className="flex flex-col items-center gap-1.5 px-6 py-16 text-center">
      <div className="text-sm font-semibold text-zinc-300">This could not be loaded</div>
      <div className="max-w-[420px] text-[12.5px] text-zinc-500 [overflow-wrap:anywhere]">{error.message}</div>
      {onRetry && (
        <button
          type="button"
          onClick={onRetry}
          className="mt-2 cursor-pointer rounded-btn border border-line px-3.5 py-1.5 text-[12.5px] font-semibold text-zinc-300 hover:border-line-strong hover:text-zinc-100"
        >
          Try again
        </button>
      )}
    </div>
  );
}
