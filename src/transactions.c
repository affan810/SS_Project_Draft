#include "../includes/server.h"

void log_transaction(int accountID, TransactionType type, float amount, float oldBalance, float newBalance)
{
    int fd = open(TRANSACTION_FILE, O_RDWR | O_CREAT, 0666);
    if (fd < 0)
    {
        perror("Failed to open transaction log");
        return;
    }

    struct flock lock;
    memset(&lock, 0, sizeof(lock));
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    lock.l_start = 0;
    lock.l_len = 0;
    fcntl(fd, F_SETLKW, &lock);

    long next_trans_id = get_next_transaction_id(fd);

    Transaction trans = {
        .transactionID = next_trans_id,
        .accountID = accountID,
        .type = type,
        .amount = amount,
        .oldBalance = oldBalance,
        .newBalance = newBalance,
        .timestamp = time(NULL)};

    lseek(fd, 0, SEEK_END);
    write(fd, &trans, sizeof(Transaction));

    lock.l_type = F_UNLCK;
    fcntl(fd, F_SETLK, &lock);
    close(fd);
}

void view_transactions(int sock, int account_no)
{
    int fd = open(TRANSACTION_FILE, O_RDONLY);
    if (fd < 0) {
        write_response(sock, "Error: Cannot open transaction history.\n");
        return;
    }

    struct flock lock;
    memset(&lock, 0, sizeof(lock));
    lock.l_type = F_RDLCK;
    lock.l_start = 0;
    lock.l_len = 0;
    fcntl(fd, F_SETLKW, &lock);

    Transaction trans;
    char buffer[8192] = {0};
    char line[512];
    int found = 0;

    sprintf(line, "\n--- Transaction History for Account %d ---\n", account_no);
    strcat(buffer, line);
    strcat(buffer, "ID    | Type         | Amount   | Old Bal  |  Final  Bal  | Date & Time\n");
    strcat(buffer, "----------------------------------------------------------------------------------\n");

    while (read(fd, &trans, sizeof(Transaction)) == sizeof(Transaction)) {
        if (trans.accountID == account_no) {
            found = 1;
            char type_str[20];
            if (trans.type == DEPOSIT)
                strcpy(type_str, "DEPOSIT");
            else if (trans.type == WITHDRAWAL)
                strcpy(type_str, "WITHDRAWAL");
            else if (trans.type == LOAN_DEPOSIT)
                strcpy(type_str, "LOAN_DEPOSIT");
            else if (trans.type == FUNDS_SENT) 
                strcpy(type_str, "MONEY SENT");
            else if (trans.type == FUNDS_RECEIVED)
                strcpy(type_str, "MONEY RECEIVED");
            else
                strcpy(type_str, "UNKNOWN");

            char time_buf[30];
            strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", localtime(&trans.timestamp));

            sprintf(line, "%-5ld | %-12s | %-9.2f | %-9.2f | %-9.2f | %s\n",
                    trans.transactionID,
                    type_str,
                    trans.amount,
                    trans.oldBalance,
                    trans.newBalance,
                    time_buf);
            strcat(buffer, line);
        }
    }

    if (!found)
    {
        strcat(buffer, "No transactions found for this account.\n");
    }

    lock.l_type = F_UNLCK;
    fcntl(fd, F_SETLK, &lock);
    close(fd);

    write_response(sock, buffer);
}

int transfer_funds(int sock, int sender_account, int receiver_account, float amount) {
    int fd = open(ACCOUNT_FILE, O_RDWR);
    if (fd < 0) {
        write_response(sock, "Error: Cannot open the accounts file. \n");
        return -1;
    }   

    long sender_offset = find_account_offset(fd, sender_account);
    long receiver_offset = find_account_offset(fd, receiver_account);

    if(sender_offset == -1) {
        write_response(sock, "Error: Cannot find the sender account \n");
        close(fd);
        return -1;
    } else if (receiver_offset == -1) {
        write_response(sock, "Error: Cannot find the receiver's account \n");
        close(fd);
        return -1;
    }

    struct flock lock1, lock2;
    memset(&lock1, 0, sizeof(lock1));
    memset(&lock2, 0, sizeof(lock2));

    lock1.l_type = F_WRLCK;
    lock1.l_whence = SEEK_SET;
    lock1.l_start = (sender_offset < receiver_offset) ? sender_offset : receiver_offset;
    lock1.l_len = sizeof(Account);

    lock2.l_type = F_WRLCK;
    lock2.l_whence = SEEK_SET;
    lock2.l_start = (sender_offset < receiver_offset) ? receiver_offset : sender_offset;
    lock2.l_len = sizeof(Account);

    // Acquire locks
    if (fcntl(fd, F_SETLKW, &lock1) == -1 || fcntl(fd, F_SETLKW, &lock2) == -1)
    {
        write_response(sock, "Error: Cannot lock accounts for transfer.\n");
        close(fd);
        return -1;
    }

    // Read accounts
    Account sender_acc, receiver_acc;
    lseek(fd, sender_offset, SEEK_SET);
    read(fd, &sender_acc, sizeof(Account));
    lseek(fd, receiver_offset, SEEK_SET);
    read(fd, &receiver_acc, sizeof(Account));

    // Check account status
    if (!sender_acc.is_active || !receiver_acc.is_active)
    {
        write_response(sock, "Error: One or both accounts are deactivated.\n");
        lock1.l_type = F_UNLCK;
        lock2.l_type = F_UNLCK;
        fcntl(fd, F_SETLK, &lock1);
        fcntl(fd, F_SETLK, &lock2);
        close(fd);
        return -1;
    }

     // Check sufficient balance
    if (sender_acc.balance < amount)
    {
        write_response(sock, "Error: Insufficient balance for transfer.\n");
        lock1.l_type = F_UNLCK;
        lock2.l_type = F_UNLCK;
        fcntl(fd, F_SETLK, &lock1);
        fcntl(fd, F_SETLK, &lock2);
        close(fd);
        return -1;
    }

    // Transfer money
    float sender_old_bal = sender_acc.balance;
    float receiver_old_bal = receiver_acc.balance;

    sender_acc.balance -= amount;
    receiver_acc.balance += amount;

    // Write back updated accounts
    lseek(fd, sender_offset, SEEK_SET);
    write(fd, &sender_acc, sizeof(Account));
    lseek(fd, receiver_offset, SEEK_SET);
    write(fd, &receiver_acc, sizeof(Account));

    // Log transactions for both accounts
    log_transaction(sender_acc.account_no, FUNDS_SENT, amount, sender_old_bal, sender_acc.balance);
    log_transaction(receiver_acc.account_no, FUNDS_RECEIVED, amount, receiver_old_bal, receiver_acc.balance);

    // Release locks
    lock1.l_type = F_UNLCK;
    lock2.l_type = F_UNLCK;
    fcntl(fd, F_SETLK, &lock1);
    fcntl(fd, F_SETLK, &lock2);
    close(fd);

    char buffer[1024];
    sprintf(buffer, "Successfully transferred %.2f from account %d to account %d.\n",
            amount, sender_account, receiver_account);
    write_response(sock, buffer);
    
    return 0;
}
