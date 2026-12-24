import { useQuery, useQueryClient } from '@tanstack/react-query';
import type { AuthStatus } from '@sakuya/shared';
import { api, ApiError } from '../lib/api';

export function useAuth() {
  const queryClient = useQueryClient();
  const { data, errorUpdateCount } = useQuery({
    queryKey: ['auth-status'],
    queryFn: api.authStatus,
    refetchInterval: ({ state }) => (!state.data && state.errorUpdateCount ? 3000 : false),
  });
  const unreachable = !data && errorUpdateCount > 0;

  return {
    loading: !data && !unreachable,
    /** The server has not answered yet, so nobody knows whether there is a login. It is asked again until it does. */
    unreachable,
    enabled: data?.enabled ?? false,
    unlocked: data?.unlocked ?? false,
    login: async (secret: string): Promise<string | null> => {
      try {
        await api.login(secret);
        queryClient.setQueryData<AuthStatus>(['auth-status'], { enabled: true, unlocked: true });
        return null;
      } catch (err) {
        const status = err instanceof ApiError ? err.status : 0;
        if (status === 401) return 'Invalid password';
        if (status === 429) return 'Too many attempts, please try again later';
        return status ? `The server could not check it: ${(err as Error).message}` : "Can't reach the server";
      }
    },
  };
}
